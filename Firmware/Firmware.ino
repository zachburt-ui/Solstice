/*
 * Waveshare ESP32-S3-POE-ETH-8DI-8RO Solstice controller
 *
 * setup() performs only deterministic subsystem initialization.  All device
 * I/O is serviced cooperatively or by the subsystem's own FreeRTOS task, so a
 * missing BLE controller, unavailable network Modbus peer, or flash-log error
 * cannot stall the rest of the energy system.
 */

/*
 * Solstice camper controller shared declarations.
 *
 * Every measurement in this project carries an age and a validity flag.  A
 * disconnected device therefore cannot leave an old value looking current in
 * the browser or, more importantly, in the automatic control logic.
 */

#include <Arduino.h> // Bring in Arduino.h so this file can use its declarations.
#include <cJSON.h> // Declare the JSON object type before Arduino generates the dashboard upload prototypes.
#include <ArduinoJson.h> // Build private settings documents with the checked PSRAM allocator.
#include <mbedtls/platform_util.h> // Clear temporary Wi-Fi and pairing credentials during migration.
#include <mbedtls/x509_crt.h> // Declare certificate writer types before Arduino generates cross-tab prototypes.
#include <mbedtls/ssl.h> // Declare TLS stream types before Arduino generates cross-tab prototypes.
#include <esp_partition.h> // Inspect the existing internal filesystem partition without formatting it.
#include <esp_littlefs.h> // Initialize only an explicitly verified blank LittleFS partition.
#include <LittleFS.h> // Bring in LittleFS.h so this file can use its declarations.
#include <Preferences.h> // Bring in Preferences.h so this file can use its declarations.
#include <nvs.h> // Check for an older Line Power trip without creating a namespace on a full partition.
#include <cerrno> // Distinguish an absent trip record from a card read error.
#include <sys/stat.h> // Read marker presence without allocating storage.
#include <SD_MMC.h> // Use the Waveshare TF socket's documented one-bit SDMMC host.
#include <driver/sdmmc_host.h> // Read the actual negotiated host clock for diagnostics.
#include <WebServer.h> // Bring in WebServer.h so this file can use its declarations.
#include <WiFi.h> // Bring in WiFi.h so this file can use its declarations.
#include <ETH.h> // Bring in the ESP32 W5500 Ethernet interface used by the target board.
#include <ArduinoOTA.h> // Accept password-free local firmware updates after the one-time USB bootstrap.
#include <esp_ota_ops.h> // Report the measured running application slot through Wi-Fi diagnostics.
#include <SPI.h> // Bring in SPI so the W5500 can use the board's fixed SPI pins.
#include <Wire.h> // Bring in I2C so the TCA9554 output expander can be controlled.
#include <BLEDevice.h> // Bring in BLEDevice.h so this file can use its declarations.
#include <freertos/FreeRTOS.h> // Expose the shared scheduler types used by the state boundary.
#include <freertos/idf_additions.h> // Allocate the History task stack in internal memory for flash-safe execution.
#include <esp_heap_caps.h> // Specify the required internal byte-addressable task memory.
#include <freertos/semphr.h> // Expose recursive mutex operations for the live state boundary.
#include <array> // Bring in array so this file can use its declarations.
#include <algorithm> // Sort ordered retained log segments before History reads them.
#include <deque> // Grow controller inventory without invalidating existing state addresses.
#include <vector> // Keep configured-device storage sized by persisted instances rather than fixed optional slots.
#include <atomic> // Publish bounded scheduler timings safely to the HTTP diagnostics task.
#include <memory> // Explicit standard ownership declarations for retained history buffers.
#include "Victron_USB.h" // Expose the VE.Direct protocol record before Arduino generates cross-tab prototypes.
#include "FTDI_USB_Host.h" // Expose generic USB lifecycle types before Arduino generates cross-tab prototypes.
#include "PinMap.ino" // Keep the board map in its own source file.
#include "RGB_Status.h" // Expose the RGB status type before Arduino generates cross-tab prototypes.
#include "Serial_Diagnostics.h" // Expose the closed-loop USB serial monitor before setup and loop.
struct VictronQueuedAdvertisement; // Let generated scan callback prototypes refer to the packet type owned by Victron.ino.
class SettingsSnapshot; // Declare the shared settings snapshot before Arduino generates cross-tab prototypes.
struct IPhonePairingSettingsRecord; // Preserve the optional SD pairing record declaration for settings APIs.

// Keep the persisted lifetime-counter record complete before Arduino generates
// cross-tab prototypes. Field order and widths are part of the energy_wh_v1
// storage format and must remain unchanged.
struct LifetimeEnergyRecord {
  uint32_t magic = 0x53455748;
  uint16_t version = 1;
  uint16_t count = 13;
  float values[13] = {};
};
static_assert(sizeof(LifetimeEnergyRecord) == 60, "LifetimeEnergyRecord layout changed");

/* WebServer does not expose the underlying NetworkServer listening state.
 * Keep the existing WebServer API and expose only that measured state so the
 * commissioning path can distinguish a bound listener from a merely-created
 * service task. */
class SolsticeWebServer : public WebServer { // Preserve the Arduino WebServer surface while exposing its bind result.
public:
  using WebServer::WebServer; // Keep every existing WebServer constructor available.
  bool listening() { return static_cast<bool>(_server); } // Report whether the underlying TCP listener completed bind/listen.
};


constexpr char SOLSTICE_VERSION[] = "v4.3.3"; // The serialized production build advances this three-part identity.
constexpr char SOLSTICE_HOSTNAME[] = "solstice"; // Keep the local Solstice mDNS hostname in one firmware-visible value.
/* Advance this only when the owner explicitly replaces the commissioning
 * Wi-Fi profile. It lets a normal firmware upload seed the requested profile
 * into NVS once without erasing unrelated commissioned device settings. */
constexpr uint16_t WIFI_COMMISSIONING_PROFILE_REVISION = 2;
constexpr uint32_t BATTERY_STALE_MS = 15000;
constexpr uint32_t CONTROLLER_STALE_MS = 12000;
constexpr uint32_t ACCOUNTING_SYNC_MAX_MS = 3000; // Require current-step inputs to be close enough in time for bus accounting.
/* Thirty-second flash logging preserves useful trends without writing the
 * onboard NOR flash every five seconds as the old removable-SD build did. */
constexpr uint32_t LOG_INTERVAL_MS = 60000; // Keep one-minute historical snapshots predictable and gentle on flash.
constexpr uint32_t SD_RETRY_MS = 30000; // Retry an absent or removed card without blocking other transports.
constexpr size_t SMARTSOLAR30_COUNT = 1;
constexpr size_t SMARTSHUNT_COUNT = 2; // Keep the current DC-load and optional inverter shunt roles together.
constexpr size_t USB_HOST_SLOT_COUNT = 4; // Keep the neutral USB host capacity shared by every protocol owner.
constexpr size_t MAX_CELLS = 32;
constexpr size_t MAX_TEMPERATURES = 8;

/* Shared state enums are serialized into the API and logs. OFFLINE means no
 * current transport; STALE means a previously known source exceeded its age;
 * INHIBITED means control policy intentionally blocked an otherwise known
 * device. These distinctions prevent "zero" from hiding missing telemetry. */
enum class DeviceHealth : uint8_t { OFFLINE, CONNECTING, ONLINE, STALE, FAULTED, INHIBITED }; // Define the shared class data layout.
enum class ChargerKind : uint8_t { SMARTSOLAR30, TRISTAR60, PROSTAR40, SUNSAVER_MPPT }; // Keep each controller's protocol family explicit.
enum class ModularDeviceFamily : uint8_t { MORNINGSTAR, VICTRON_SMARTSOLAR, JBD_BATTERY, VICTRON_SMARTSHUNT, LOCAL_IO, PZEM_AC, PZEM_DC, JRTH424_ENVIRONMENT, XY_MD02_ENVIRONMENT }; // Append the new wire map without changing any saved family number.
enum class ModularDeviceTransport : uint8_t { ETHERNET, BLUETOOTH_LE, USB, BOARD_IO, RS485 }; // Keep optional transport selection separate from device identity.
enum class ChargeStage : uint8_t { OFF, BULK, ABSORPTION, FLOAT, STORAGE, EQUALIZE, FAULT, UNKNOWN, DISCONNECTED, NIGHT, NIGHT_CHECK }; // Append operating states so saved stage codes keep their values.
enum class CommandOrigin : uint8_t { AUTOMATIC, MANUAL, SAFETY }; // Define the shared class data layout.
enum class BatteryHeaterMode : uint8_t { OFF, AUTOMATIC, ON }; // Define the production JBD heater policy modes.
enum class JbdHeaterCommandPath : uint8_t { NONE, DIRECT_TEMPERATURE, TIMED_E4 }; // Keep timed requests separate from physical heater readback.
enum class OperatingMode : uint8_t { ACTIVE, STORAGE }; // Select policy without duplicating the control system.
struct StorageEntry { // A mode save only releases manual selections on the edge into Storage.
  static bool starts(OperatingMode before, OperatingMode after) { return before != after && after == OperatingMode::STORAGE; } // A repeated save leaves later choices intact.
  template<class Config> static bool autoInverter(const Config &config) { // Use the candidate interface when a save also changes equipment.
    return config.inverterRemote.configured(); // Delegate only to an explicitly selected, valid remote mode.
  } // Both persistence formats record this same decision.
  template<class Config> static void release(Config &config) { // Change normal operating requests without touching raw relay overrides.
    config.camperDcMode = 0; // Return the DC load request to automatic operation.
    config.inverterManualMode = 0; // Release the old manual inverter request.
    config.inverterRemote.automaticSocEnabled = autoInverter(config); // Apply the same interface check used at save time.
  } // Runtime state is invalidated only by the live control owner.
  template<class Config> static bool matches(const Config &config) { // Reject a staged document that would restore a conflicting hold.
    return !config.camperDcMode && !config.inverterManualMode && config.inverterRemote.automaticSocEnabled == autoInverter(config); // Check before the live exchange.
  } // Preserve the original document for failure recovery.
}; // Shared by the settings adapters and live decisions.
enum class GeneratorInterface : uint8_t { CONTACT, PULSE, LATCHED }; // Describe how RO7 is used by the remote-start interface.
enum class GeneratorPhase : uint8_t { OFF, STARTING, WARMUP, RUNNING, COOLDOWN, STOPPING, FAULT, MANUAL }; // Expose generator sequencing state.
enum class AtsSource : uint8_t { OFF, LINE_POWER, INVERTER, AUTO }; // Describe the observed CENYB source position; AUTO is retained for API compatibility only.
enum class InverterRemoteMode : uint8_t { UNCONFIGURED, MAINTAINED, PULSE_TOGGLE };
enum class AtsPhase : uint8_t { OFF, OPENING, WAITING_OPEN, CLOSING, CONFIRMED, FAULT }; // Expose CENYB observation and momentary Transfer Assist progress.
enum class MeasurementQuality : uint8_t { UNKNOWN, MEASURED, CALCULATED, INFERRED, INVALID }; // Preserve provenance internally.

struct TimedValue { // Define the shared timed value data layout.
  // `sampleMs` uses the monotonic Arduino clock, so freshness remains correct
  // before NTP synchronization and across wall-clock corrections.
  float value = NAN;
  uint32_t sampleMs = 0;
  bool valid = false;

  bool fresh(uint32_t maximumAgeMs) const {
    return valid && static_cast<uint32_t>(millis() - sampleMs) <= maximumAgeMs;
  }
  void set(float nextValue) {
    value = nextValue;
    sampleMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    valid = isfinite(nextValue);
  }
  void setAt(float nextValue, uint32_t observedMs) { // Preserve acquisition time when a detached read is applied later.
    value = nextValue; sampleMs = observedMs; valid = isfinite(nextValue); // Keep freshness tied to the actual observation.
  }
};

#include "HeaterDraw.h" // Derive heater draw independently of equipment control.
struct BatteryState { // Define the shared battery state data layout.
  /* Readings belong to one pack. JBD current is positive while charging and
   * negative while discharging. Cell values are millivolts; temperatures are
   * degrees Celsius. No SmartShunt measurement belongs in this structure. */
  TimedValue jbdVoltageV;
  TimedValue jbdCurrentA;
  TimedValue jbdPowerW;
  TimedValue remainingAh; // Keep remaining amp-hours when the BMS reports them.
  TimedValue nominalCapacityAh; // Keep the BMS nominal capacity when it reports it.
  TimedValue jbdSocPct;
  std::array<uint16_t, MAX_CELLS> cellMv{};
  size_t cellCount = 0;
  std::array<float, MAX_TEMPERATURES> temperaturesC{};
  size_t temperatureCount = 0;
  uint16_t protectionFlags = 0;
  bool chargeFet = false;
  bool dischargeFet = false;
  bool heaterOn = false;
  bool heaterStateKnown = false; // Keep heater telemetry validity separate from a commanded state.
  uint32_t heaterSampleMs = 0; // Keep the last JBD heater-state sample time.
  bool heaterProtocolSupported = false; // Keep exact heated-BMS capability separate from generic JBD telemetry.
  bool heaterCommandRetrySuppressed = false; // Stop repeating a live BMS operation rejection until the BLE session is re-established.
  uint8_t heaterCommandRetryStatus = 0xFF; // Preserve the status that caused automatic heater retries to stop.
  bool heaterControlVerified = false; // Keep successful command/readback evidence separate from a published protocol capability.
  bool heaterLastCommandVerified = false; // Keep the result of the most recent heater transaction.
  bool heaterLastCommandAcknowledged = false; // Keep the most recent JBD command acknowledgement state.
  uint8_t heaterLastCommand = 0; // Keep the most recent JBD heater command code.
  uint8_t heaterLastStatus = 0xFF; // Keep the most recent JBD heater response status.
  JbdHeaterCommandPath heaterCommandPath = JbdHeaterCommandPath::NONE; // Keep the command path that last established heater control.
  uint32_t heaterControlSampleMs = 0; // Keep the time of the most recent heater command result.
  bool heaterTimedRequested = false;
  bool heaterTimedPending = false;
  bool heaterTimedWaiting = false;
  bool heaterTimedWindowOpen = false; // Recent transmission, not a measured heater-running flag.
  uint32_t heaterTimedLastTxMs = 0;
  uint32_t heaterTimedLastAckMs = 0;
  HeaterDraw heaterDraw; // Retain an independent estimate for this connection only.
  bool heaterEnergyAccepted = false; // Accepted pulse used only for energy estimates.
  uint32_t heaterEnergyTxMs = 0; // Do not extend estimated energy on an unacknowledged refresh.
  char heaterControlResult[128] = {}; // Keep the exact latest heater control result for diagnostics and logging.
  bool balancing = false; // Keep the BMS balancing indication when the protocol exposes it.
  uint16_t balanceLowMask = 0; // Keep the JBD low-side balance bitmap when exposed.
  uint16_t balanceHighMask = 0; // Keep the JBD high-side balance bitmap when exposed.
  bool balanceChargeRequired = false; // Keep the cell-condition request for a full balancing charge.
  bool balanceChargeComplete = false; // Keep the cell-condition completion state for post-balance load policy.
  uint16_t cycleCount = 0; // Keep the reported BMS cycle count when available.
  uint8_t softwareVersion = 0; // Keep the reported JBD software revision when available.
  char hardwareId[32] = {}; // Keep the reported JBD hardware identity when available.
  bool hardwareIdKnown = false; // Keep hardware identity validity separate from the text buffer.
  bool hardwareIdLive = false; // Keep live identity evidence separate from the commissioned profile retained offline.
  bool jbdConnected = false;
  uint32_t jbdSampleMs = 0; // Time of the latest valid basic report for this connection.
  uint32_t jbdIntervalMs = 0; // Measure actual report spacing independently of the request schedule.
  int16_t jbdCurrentCounts = 0; // Retain the signed current register for comparison with the scaled reading.
  uint8_t jbdMaPerCount = 0; // Record the unit selected by this same basic response.
  uint32_t jbdCellSampleMs = 0;
  uint8_t reportedCellCount = 0; // Cell count from the basic-information frame used to validate complete cell replies.
  bool jbdFresh() const {
    return jbdConnected && jbdSampleMs && static_cast<uint32_t>(millis() - jbdSampleMs) <= BATTERY_STALE_MS;
  }
  bool cellsFresh() const {
    return jbdConnected && cellCount && cellCount == reportedCellCount && jbdCellSampleMs &&
           static_cast<uint32_t>(millis() - jbdCellSampleMs) <= BATTERY_STALE_MS; // Use elapsed milliseconds since boot to track timing without waiting.
  }
  bool chargeAllowed() const;
  bool dischargeAllowed() const; // Test the live discharge path before reporting a heater hold.
  bool timedHeatAccepted(uint32_t now) const; // A live acknowledgement describes a request, never pad operation.
  bool heaterFeedbackFresh(uint32_t now) const { // Keep the raw status flag distinct from the timed command.
    return jbdFresh() && heaterStateKnown && heaterSampleMs && now-heaterSampleMs<=BATTERY_STALE_MS; // Reject aged flags even on a connected pack.
  } // End of read-only heater feedback check.
  float maximumCellV() const;
  float minimumCellV() const;
  float cellDeltaV() const;
  float minimumTemperatureC() const; // Return the coldest fresh JBD temperature.
  float maximumTemperatureC() const; // Return the hottest fresh JBD temperature.
  bool temperaturesFresh() const; // Report whether all required temperature data are current.
};

struct DcLoadMeterState { // Define the shared dc load meter state data layout.
  /* Dedicated camper-load branch. `currentA` preserves the signed SmartShunt
   * wire value; consumption is negative. `powerW()` exposes only nonnegative
   * consuming-load watts and returns NAN when either input is stale. */
  TimedValue voltageSenseV;
  TimedValue socPct; // Keep the measured SmartShunt percentage separate from JBD and circuit measurements.
  TimedValue currentA; // Negative for consuming DC loads.
  TimedValue measuredPowerW; // Optional direct meter watts; Victron keeps V x I.
  uint32_t firstResponseMs=0, lastResponseMs=0, sampleRecoveries=0;
  void noteValidResponse() { // Timestamp a complete decoded voltage/current sample.
    const uint32_t now=millis();
    if(!firstResponseMs) firstResponseMs=now;
    if(lastResponseMs && now-lastResponseMs>BATTERY_STALE_MS) ++sampleRecoveries;
    lastResponseMs=now;
  }

  bool fresh() const {
    return voltageSenseV.fresh(BATTERY_STALE_MS) && currentA.fresh(BATTERY_STALE_MS);
  }
  float powerW() const { // Power in watts requires compatible voltage and current samples.
    // A conventionally oriented Victron shunt reports load discharge current
    // as negative. The branch load is V * -I, clamped at zero.
    return fresh() ? (measuredPowerW.fresh(BATTERY_STALE_MS) ? max(0.0f, measuredPowerW.value) : max(0.0f, -voltageSenseV.value * currentA.value)) : NAN;
  }
};

/* Optional second Victron SmartShunt branch. It remains invalid and absent from
 * live views until its identity is enabled and it actually reports telemetry. */
using InverterLoadMeterState = DcLoadMeterState; // Reuse the proven SmartShunt measurement boundary for the future inverter branch.

struct PzemAcMeterState { // Keep one runtime measurement state for each configured PZEM-016 instance.
  char id[24] = {}; // Preserve the registry identity that owns this response.
  uint8_t unitId = 1; // Keep the configured Modbus slave address with the live state.
  bool dc = false; // PZEM-017 uses a distinct map and 8N2 framing.
  TimedValue voltageV; // Preserve measured AC voltage and its freshness.
  TimedValue currentA; // Preserve measured AC current and its freshness.
  TimedValue activePowerW; // Preserve measured active AC watts and its freshness.
  TimedValue energyWh; // Preserve the meter's cumulative active energy counter.
  TimedValue frequencyHz; // Preserve measured AC frequency.
  TimedValue powerFactor; // Preserve measured power factor.
  uint16_t alarmStatus = 0; // Preserve the meter alarm register without treating it as a watt value.
  bool alarmKnown = false; // Keep alarm-readback validity separate from a cleared alarm.
  bool connected = false; // Require a valid current Modbus response before publishing the meter online.
  uint32_t lastRequestMs = 0; // Preserve request timing for bounded polling diagnostics.
  uint32_t lastResponseMs = 0; // Preserve response timing for freshness and diagnostics.
  uint32_t replyIntervalMs = 0; // Measure consecutive valid AC replies on the controller independently of dashboard sampling.
  uint32_t longestReplyIntervalMs = 0; // Retain delays caused by other bus traffic or lost replies for commissioning.
  uint32_t validReplies = 0; // Distinguish repeated HTTP observations from distinct meter replies.
  uint32_t responseFailures = 0; // Count failed or invalid responses without manufacturing a reading.
  bool fresh() const { // Report only a recent complete measurement block.
    return connected && lastResponseMs && static_cast<uint32_t>(millis() - lastResponseMs) <= CONTROLLER_STALE_MS;
  }
};

struct EnvironmentSensorState { // One sample belongs to one saved sensor and one wire map.
  uint8_t readFunction = 0; // Only the response to this sensor's most recent request can supply air readings.
  char id[24] = {}; // Preserve the configured registry identity for every response.
  uint8_t unitId = 1; // Preserve the Modbus unit selected during commissioning.
  TimedValue temperatureC; // Store signed tenths-of-a-degree Celsius after CRC and range validation.
  TimedValue humidityPct; // Store unsigned tenths-of-percent relative humidity after validation.
  bool connected = false; // A configured identity is not a live device until a valid response arrives.
  uint32_t lastRequestMs = 0; // Preserve request timing for diagnostics.
  uint32_t lastResponseMs = 0; // Use the complete response time as the freshness origin.
  uint32_t responseFailures = 0; // Count bad, incomplete or timed-out responses without fabricating values.
  bool fresh() const { // Make stale readings unavailable to climate decisions while retaining them for diagnostics.
    return connected && lastResponseMs && static_cast<uint32_t>(millis() - lastResponseMs) <= CONTROLLER_STALE_MS;
  }
};

struct ControllerState { // Define the shared controller state data layout.
  /* Common charger presentation. PV fields are source-side and charge fields
   * are battery-side. A controller without a direct response stays invalid;
   * the accounting layer never manufactures a charger reading. */
  char id[24] = {}; // Stable registry key for telemetry, controls and historical records.
  char name[48] = {}; // Display name may change without changing logged identity.
  char serial[32] = {}; // Reported device serial, independent of the transport address.
  ChargerKind kind = ChargerKind::SMARTSOLAR30; // Protocol family selects the driver and measurement decoding.
  DeviceHealth health = DeviceHealth::OFFLINE; // Only current observations can establish online status.
  ChargeStage stage = ChargeStage::UNKNOWN; // Unknown until the charger reports a recognized stage.
  TimedValue pvVoltageV; // Panel-side potential in volts.
  TimedValue pvCurrentA; // Array current in amperes, distinct from charge current.
  TimedValue pvPowerW; // Panel-side watts before conversion losses.
  TimedValue batteryVoltageV; // Voltage at the charger terminals, not a battery probe.
  TimedValue absorptionSettingV, floatSettingV;
  TimedValue chargeCurrentA; // Current delivered by this charger in amperes.
  TimedValue chargePowerW; // Output watts, separate from array input.
  TimedValue controllerTemperatureC; // Controller temperature in Celsius with its own sample age.
  TimedValue dailyYieldKwh; // Native reporting-day counter in kilowatt-hours.
  TimedValue maximumPowerTodayW; // Peak output in watts during the current reporting day.
  uint32_t faultBits = 0; // Driver fault flags retained for diagnosis.
  uint32_t alarmBits = 0; // Warnings can be present without a latched fault.
  bool safetyInhibited = false; // Keep a temporary battery-safety inhibit separate from the configured source enable state.
  bool enabled = true; // Installation choice is independent of communication health.
  bool controlOnline = false; // Current ability to attempt commands, separate from telemetry.
  uint32_t lastSeenMs = 0; // Monotonic time of the most recent device observation.
  uint32_t firstResponseMs=0, lastResponseMs=0, sampleRecoveries=0;
  void noteValidResponseAt(uint32_t observedMs) { // Track a completed protocol response at its actual acquisition time.
    if (!firstResponseMs) firstResponseMs = observedMs; // Retain the first real sample time.
    if (lastResponseMs && observedMs - lastResponseMs > CONTROLLER_STALE_MS) ++sampleRecoveries; // Count a real freshness-gap recovery.
    lastResponseMs = lastSeenMs = observedMs; // Keep both state timestamps bound to the acquired data.
  }
  void noteValidResponse() { noteValidResponseAt(millis()); } // Preserve the existing synchronous caller contract.
};

struct InverterSocSettings {
  float cutoffPct = 2.0f;
  float restartPct = 50.0f;
  float reservePct = 2.0f;
  bool valid() const {
    return isfinite(cutoffPct) && isfinite(restartPct) && isfinite(reservePct) &&
        reservePct >= 0.0f && cutoffPct >= reservePct && restartPct > cutoffPct && restartPct <= 100.0f;
  }
};

struct InverterRemoteSettings {
  InverterRemoteMode mode = InverterRemoteMode::UNCONFIGURED;
  bool configured() const { return mode != InverterRemoteMode::UNCONFIGURED && valid(); } // A selected switch type and valid timing define the interface.
  bool automaticSocEnabled = false;
  uint32_t pulseDurationMs = 0;
  uint32_t feedbackTimeoutMs = 0;
  bool valid() const {
    if (mode == InverterRemoteMode::UNCONFIGURED) return !automaticSocEnabled && feedbackTimeoutMs == 0; // Unassigned interfaces cannot request automatic operation.
    if (feedbackTimeoutMs == 0 || feedbackTimeoutMs > 2147483647UL) return false;
    if (mode == InverterRemoteMode::PULSE_TOGGLE)
      return pulseDurationMs > 0 && pulseDurationMs <= 2147483647UL; // Require a bounded push-button interval.
    return mode == InverterRemoteMode::MAINTAINED; // A maintained contact uses the feedback timeout alone.
  }
};

struct ChargeCurrentLimitSettings { // Bank supervision is opt-in and independent of each charger's internal protection.
  char lineMeterId[24]={}; // Empty selects the single enabled AC Power Monitor.
  bool lineConfigured=false; // Preserve legacy records until the first explicit AC setting is committed.
  struct LineSettings { // AC input limits are separate from every charger's DC output.
    uint32_t supplyA=15, restartMs=30000; // Use the smallest offered connection and require stable spare capacity after a shed.
    float fullDrawA=0, reserveA=1; // Zero means unknown charger input, never a zero-cost start.
    bool valid() const { // Match the four connections without assuming a particular camper rating.
      return (supplyA==15 || supplyA==20 || supplyA==30 || supplyA==50) && // The selected connection is the AC budget.
        isfinite(fullDrawA) && fullDrawA>=0 && fullDrawA<=100 && // Size inputs within the AC meter range.
        isfinite(reserveA) && reserveA>=0 && reserveA<=50 && // Headroom is additional to the full input.
        restartMs>=5000 && restartMs<=3600000; // Require several measurements and rollover-safe timers.
    } // End AC settings validation.
  } line; // Store one shared budget beside the existing charger ratings.
  struct CellProfile { // Each row starts a constant C-rate range, with no interpolation.
    static constexpr uint8_t maxBands=8; // Bound storage in the controller configuration and the editor.
    struct Band { // A boundary and its three charge-level columns.
      float fromC=0, rates[3]={}; // C-rate times the limiting installed capacity gives bank amps.
      bool above=false; // An exclusive boundary belongs to the preceding row at equality.
    }; // End temperature step.
    uint8_t count=0; // No saved Custom table until a complete edit is committed.
    float throughC=0, midPct=0, highPct=0; // Inclusive end temperature and inclusive lower charge-level bands.
    Band bands[maxBands]{}; // Adjacent ranges share a single endpoint, so they cannot overlap.
    static const CellProfile &eve() { // Preserve all original LF230 boundaries including exactly 45 C.
      static const CellProfile profile{3,55,80,90,{{10,{.37f,.37f,.12f}},{25,{1,.8f,.5f}},{45,{.5f,.5f,.4f},true}}}; // Read-only preset.
      return profile; // Share one table with the policy and the editor.
    } // End preset.
    bool valid() const { // Reject a partial or ambiguous table even while using another preset.
      if (!count || count>maxBands || bands[0].above || !isfinite(throughC) || !(midPct>0 && midPct<highPct && highPct<100)) return false; // Both state-of-charge divisions must be usable.
      for (uint8_t i=0;i<count;i++) { // Do not sort or silently merge user entries.
        if (!isfinite(bands[i].fromC) || (i && bands[i].fromC<=bands[i-1].fromC) || bands[i].fromC>=throughC) return false; // Keep ascending, finite, nonempty ranges.
        for (float rate:bands[i].rates) if (!isfinite(rate) || rate<0) return false; // Zero deliberately disables charging in a range.
      } // Checked every active row.
      return true; // All cells in the table are defined.
    } // End profile validation.
    float rate(float c,float soc) const { // Evaluate the most recent applicable step.
      if (!count || !isfinite(c) || !isfinite(soc) || soc<0 || soc>=100 || c<bands[0].fromC || c>throughC) return 0; // Never extend an edge beyond the table.
      uint8_t i=0; // The first lower bound is inclusive.
      while (i+1<count && (c>bands[i+1].fromC || (c==bands[i+1].fromC && !bands[i+1].above))) ++i; // Use the specified side of a shared boundary.
      return bands[i].rates[soc>highPct?2:soc>midPct?1:0]; // Full charge is handled before the lookup.
    } // End stepped lookup.
  } savedCells; // Keep Custom values independent of the selected profile.
  bool custom=false; // Select the saved table without changing its contents.
  const CellProfile &cells() const { return custom?savedCells:CellProfile::eve(); } // Use the same data for heat, display and charging.
  bool lf230 = false; // Apply the selected EVE temperature and charge table only on explicitly configured banks.
  bool preheat=false; // Offer charge-assisted heat independently of maintenance mode.
  float preheatTargetC=12.0f; // Save the selected coldest-cell target beside the optional charge profile.
  uint32_t stageMs=5000; // Require a settled bank measurement before adding a charger.
  float lineChargerA = 0, vehicleChargerA = 0; // Reserve the selected maximum output for each enabled switch-only charger of that type.
  bool adaptive() const { return configured && (lf230 || custom); } // Keep the earlier fixed-limit choice available.
  bool configured = false;
  bool overrideManual = false;
  float ceilingA = 0.0f;
  float recoveryA = 0.0f;
  uint32_t minimumOffMs = 0;
  bool valid() const {
    return line.valid() && !(lf230 && custom) && (!(custom || savedCells.count) || savedCells.valid()) && // Never select a missing or invalid Custom table.
      isfinite(lineChargerA) && lineChargerA>=0 && isfinite(vehicleChargerA) && vehicleChargerA>=0 && // Unknown source ratings must stay at zero until configured.
        isfinite(ceilingA) && ceilingA >= 0.0f &&
        isfinite(recoveryA) && recoveryA >= 0.0f && minimumOffMs <= 2147483647UL &&
        isfinite(preheatTargetC) && (custom ? (!preheat || (preheatTargetC>=savedCells.bands[0].fromC && preheatTargetC<=savedCells.throughC)) : (preheatTargetC>=10 && preheatTargetC<=40)) && stageMs>=1 && stageMs<=2147483647UL && // Bound the target and wrap-safe sample separation.
           (!adaptive() || (overrideManual && recoveryA==0)) && // An SD reload must use the same adaptive protections as the live settings edit.
           (!configured || (ceilingA > 0.0f && recoveryA < ceilingA && minimumOffMs > 0));
  }
};

struct LinePowerControl { // Separate appliance priority from the latched supply overload.
  static constexpr uint32_t freshMs=2200UL; // A healthy meter is scheduled every second.
  static constexpr uint32_t sustainedMs=2000UL; // Require persistence across at least three actual AC samples.
  enum class Opening:uint8_t { IDLE, REQUESTED, OPEN, FAILED }; // A command alone never proves contact position.
  Opening opening=Opening::IDLE; // Feedback belongs to this trip only.
  bool tripped=false, stored=false, restart=false, priorOn=false, onLine=false, permitted=false; // No initial permission without an actual measurement.
  bool memoryFault=false,saveReported=false; // A storage failure is not evidence of excess current.
  bool currentKnown=false, over=false, waitingOffSample=false; // Distinguish lost telemetry from an empty supply.
  bool freshSupply=false; // A meter sample from the former source cannot qualify a Line Power trip.
  uint8_t overloadSamples=0; // Repeated control passes do not count as new evidence.
  uint32_t lastSample=0,overSince=0,freeSince=0,afterMs=0,openedAt=0; // All comparisons are unsigned elapsed times.
  float amps=NAN,tripA=NAN,tripLimitA=NAN; // Retain the triggering reading when the output loses power.
  const char *reason="Waiting for AC reading"; // One capacity result for all consumers.
  void invalidate(uint32_t now); // Recheck input after switching sources, replacing a meter or changing the budget.
  void stoppedAt(uint32_t now); // Discard charger-on samples before assessing appliance headroom.
  bool allowed(uint32_t now) const; // Recheck age at the actual relay write.
  uint32_t restartSeconds(uint32_t delayMs,uint32_t now) const; // Declare the meter-based display helper before Arduino generates prototypes.
  bool observe(const ChargeCurrentLimitSettings::LineSettings &s,uint32_t now,bool supplied,bool running,bool offConfirmed,uint32_t stamp,float total,bool alarm,bool canOpen=true); // Return true only for a newly qualified shutdown.
}; // End Line Power supervision.

inline void LinePowerControl::invalidate(uint32_t now) { // Recheck input after switching sources, replacing a meter or changing the budget.
  afterMs=now; waitingOffSample=true; freeSince=lastSample=overSince=0; overloadSamples=0; over=false; // Drop timing windows, never a trip.
  freshSupply=false; // Require a reading from the new connection or meter.
  permitted=currentKnown=false; amps=NAN; reason="Waiting for AC reading"; // Require post-change measurements.
} // End new measurement window.

inline void LinePowerControl::stoppedAt(uint32_t now) { // Discard charger-on samples before assessing appliance headroom.
  reason="Waiting for AC reading"; // Do not retain the former permission after the output goes off.
  restart=true; priorOn=false; freeSince=0; waitingOffSample=true; afterMs=now; permitted=false; // Keep independent overload qualification running.
} // End charger-off edge.

inline bool LinePowerControl::allowed(uint32_t now) const { return !tripped && onLine && permitted && currentKnown && now-lastSample<=freshMs; } // Recheck age at the actual relay write.

inline uint32_t LinePowerControl::restartSeconds(uint32_t delayMs,uint32_t now) const { // Use the same qualifying meter samples as the restart decision.
  if(!restart || !freeSince || !currentKnown || tripped || now-lastSample>freshMs)return 0; // Hide stale, cancelled or interrupted intervals.
  const uint32_t elapsed=lastSample-freeSince; // A stopped meter cannot advance a restart timer.
  return elapsed<delayMs?(delayMs-elapsed+999UL)/1000UL:0; // Show whole seconds remaining only while the delay is running.
} // This value is for display and never grants charging.

inline bool LinePowerControl::observe(const ChargeCurrentLimitSettings::LineSettings &s,uint32_t now,bool supplied,bool running,bool offConfirmed,uint32_t stamp,float total,bool alarm,bool canOpen) { // Return true only for a newly qualified shutdown.
  const bool stopped=priorOn && !running; priorOn=running; // Never count a sample made before the charger was removed.
  if (onLine!=supplied) { onLine=supplied; invalidate(now); } // Discard inverter and previous-source readings.
  if (stopped) stoppedAt(now); // Also capture a release observed without a local command.
  permitted=false; // Only a positive decision grants capacity.
  currentKnown=supplied && stamp && now-stamp<=freshMs && isfinite(total) && total>=0 && total<=100; // A missing sample cannot establish headroom.
  if (!freshSupply && currentKnown && stamp!=afterMs && stamp-afterMs<0x80000000UL) freshSupply=true; // A complete new sample belongs to this source.
  currentKnown=currentKnown && freshSupply; // Ignore readings from an earlier supply selection.
  amps=currentKnown?total:NAN; // Do not substitute zero for an unavailable instrument.
  if (tripped) { reason=memoryFault?"Check Line Power fault memory":"Line Power overload"; return false; } // Preserve the actual cause through later samples.
  if (!currentKnown || !s.valid()) { // A lost connection immediately sheds a running charger.
    freeSince=lastSample=overSince=0; overloadSamples=0; over=false; restart|=running; // A gap also breaks transient qualification.
    reason=supplied?"Waiting for AC reading":"Line Power unavailable"; return false; // Keep the charge request separate.
  } // End missing or unusable input.
  const bool newReading=stamp!=lastSample; // The processor runs much faster than the meter.
  if (newReading) { // Count independent readings and elapsed measurement time.
    if (!lastSample || stamp-lastSample>freshMs) { overloadSamples=0; freeSince=0; } // Never bridge a missed observation.
    lastSample=stamp; // All timing follows the meter rather than the dashboard.
    over=total>float(s.supplyA); // Insufficient room for a future start is never an overload.
    if (!over) overloadSamples=0; // One normal measurement cancels transient qualification.
    else if (!overloadSamples) { overloadSamples=1; overSince=stamp; } // First excessive sample already blocks the charger.
    else if (overloadSamples<255) ++overloadSamples; // Saturate safely even if the sample interval changes.
    if (canOpen && overloadSamples>=3 && stamp-overSince>=sustainedMs) { // Trip independently of any heater or charging request.
      tripped=true; opening=Opening::REQUESTED; openedAt=now; tripA=total; tripLimitA=s.supplyA; // Preserve the cause until a deliberate reset.
      reason="Line Power overload"; return true; // The caller explicitly stops the charger before opening the pair.
    } // End high-high decision.
  } // End distinct measurement processing.
  if (alarm) { restart=true; freeSince=0; reason="AC monitor alarm"; return false; } // A valid high reading still qualified the independent trip above.
  if (!(s.fullDrawA>0)) { freeSince=0; reason="Set full AC draw"; return false; } // Never infer maximum input from a tapered charge.
  if (!running && (!offConfirmed || (waitingOffSample && (stamp==afterMs || stamp-afterMs>=0x80000000UL)))) { // Only a real off measurement can justify starting.
    freeSince=0; reason=offConfirmed?"Waiting for AC reading":"Checking charger output"; return false; // Preserve restart state.
  } // End off measurement requirement.
  waitingOffSample=false; // This sample belongs to the current supply and output state.
  if (total+s.reserveA+(running?0.0f:s.fullDrawA)>float(s.supplyA)) { // Running current already includes the full appliance and actual charger load.
    restart=true; freeSince=0; // Clear the restart window whenever the available current is insufficient.
    reason=!running && s.fullDrawA+s.reserveA>float(s.supplyA)?"Charger and reserve exceed supply":"Appliances using Line Power"; // Identify an allowance that cannot fit even in an empty camper.
    return false; // Keep the same load-shedding decision and independent overload response.
  } // End normal shedding.
  if (!running && restart) { // Require stable headroom even after the load drops.
    if (!freeSince) freeSince=stamp; // Start with the first qualifying off reading.
    if (stamp-freeSince<s.restartMs) { reason="Checking AC current"; return false; } // Keep the log stable while the dashboard shows the seconds remaining.
  } // End delayed recovery.
  permitted=true; restart=false; freeSince=0; reason="Capacity available"; return false; // Battery and equipment checks remain separate.
} // End Line Power current decision.
extern LinePowerControl linePowerControl; // Single runtime shared by the meter, transfer sequence and charger.

struct ChargeVoltageSettings {
  uint16_t pauseCv = 0, resumeCv = 0, batteryMaxCv = 0;
  bool enabled = false;
  bool valid() const {
    return (!enabled && !pauseCv && !resumeCv) ||
        (resumeCv > 0 && resumeCv < pauseCv && pauseCv <= batteryMaxCv && batteryMaxCv <= 0x7fff);
  }
  uint32_t packed() const {
    return (enabled ? 0x80000000UL : 0UL) | (static_cast<uint32_t>(pauseCv) << 16) | resumeCv;
  }
};

enum class TransferDesign : uint8_t { UNCONFIRMED, LEGACY, DUAL }; // Never infer the fitted switch from a previous relay assignment.
struct TransferHardware { // Keep transfer ownership separate from the old assist output.
  TransferDesign design = TransferDesign::UNCONFIRMED; // A pre-conversion card supplies no evidence of the fitted hardware.
  uint8_t inverter = 0, linePower = 0; // No contactor channels exist until explicitly assigned together.
  bool keepOffOnRestart = false; // Older dual installations have no stored Off preference and retain Auto startup.
  bool dual() const { return design == TransferDesign::DUAL; } // Shorten checks shared by the settings and control paths.
  bool owns(uint8_t channel) const { return dual() && channel && (channel == inverter || channel == linePower); } // Reserve the complete pair.
  bool valid() const { // Reject a missing, duplicated, out-of-range or mixed-mode pair before any bit operation.
    if (!dual()) return (design == TransferDesign::UNCONFIRMED || design == TransferDesign::LEGACY) && !inverter && !linePower && !keepOffOnRestart; // No dormant channel aliases.
    return inverter >= 1 && inverter <= 8 && linePower >= 1 && linePower <= 8 && inverter != linePower; // Both channels are required.
  } // End hardware validation.
  const char *name() const { return dual() ? "Dual contactor" : design == TransferDesign::LEGACY ? "Senway B/CENYB" : "Unconfirmed"; } // Stable private file value.
}; // End transfer wiring.

struct ControllerConfiguration { // Define the shared controller configuration data layout.
  ChargeVoltageSettings chargeVoltage;
  ChargeCurrentLimitSettings chargeCurrentLimit;
  InverterSocSettings inverterSoc;
  InverterRemoteSettings inverterRemote;
  /* Persisted commissioning values. Voltages are V, current is A,
   * temperatures are degrees C, Modbus addresses are zero-based PDU addresses, and
   * MAC/key/serial values pin physical identity across reconnects. */
  uint32_t loggingIntervalSeconds = 60; // Persist the selected telemetry recording cadence.
  uint32_t loggingReserveMiB = 512; // Retain card history until the selected free-space reserve.
  bool commissioned = false; // Tracks completed installation setup.
  bool chargerServiceEnabled = true; // Keep direct charger servicing enabled without a relay shim.
  bool TriStar60Enabled = true; // Keep the independent TriStar60 path enabled.
  bool ProStar40Enabled = true; // Keep the UMC-1 ProStar40 path enabled.
  char smartShuntMac[18] = {}; // Peer address for the configured Bluetooth shunt.
  char smartShuntKeyHex[33] = {}; // Private advertisement key, never part of the public dashboard.
  char batteryChemistry[10] = "lifepo4"; // Persist the selected battery chemistry without changing existing lithium behavior.
  float batteryCapacityAh = 0.0f; // Keep an optional rated capacity; zero means unspecified rather than a guessed size.
  char batteryMonitorId[24] = "auto"; // Select automatic instrumentation, voltage-only limits, or one named bank monitor.
  struct ChargeProfile { // Keep each manufacturer's whole-bank values separate from all other chemistries.
    float ceilingV=0, resumeV=0, absorptionV=0, floatV=0, coefficient=0; // Use volts at 25 C and millivolts per degree for the whole bank.
    float chargedV=0, tailA=0; // Require measured voltage and current together for a completion claim.
    uint16_t qualifyS=0, intervalDays=0; // Zero disables the corresponding optional behavior.
    bool configured() const { return ceilingV || resumeV || absorptionV || floatV || coefficient || chargedV || tailA || qualifyS || intervalDays; } // An untouched profile must not change the installation.
    bool valid(bool lithium) const { // Reject incomplete limits, reversed thresholds and unsupported periodic equalization assumptions.
      if (!configured()) return true; // Retain cards written before individual profiles were available.
      if (!isfinite(ceilingV)||!isfinite(resumeV)||!isfinite(absorptionV)||!isfinite(floatV)||!isfinite(coefficient)||!isfinite(chargedV)||!isfinite(tailA)) return false; // Never convert an invalid reading to a target.
      if (!(0<resumeV && resumeV<absorptionV && absorptionV<=ceilingV && ceilingV<=327.67f && floatV>=0 && floatV<=absorptionV)) return false; // Keep the re-enable point below absorption and the hard limit.
      if (!chargedV && !tailA && !qualifyS && !intervalDays) return true; // Limit-only profiles cannot report measured completion.
      return chargedV>resumeV && chargedV<=absorptionV && tailA>0 && qualifyS>0 && (!intervalDays || lithium); // Only explicitly scheduled lithium storage can request a periodic charge.
    } // Validate the voltage curve independently from the selected transport.
    float target(float base, float temperature) const { // Adjust a reference with an actual pack temperature, never board or ambient temperature.
      if (!(base>0) || (coefficient!=0 && !isfinite(temperature))) return NAN; // An unset stage or missing thermal input has no available target.
      const float adjusted=coefficient==0 ? base : base+(temperature-25.0f)*coefficient*0.001f; // Apply the signed coefficient once to the complete bank.
      return isfinite(adjusted) && adjusted>0 ? (ceilingV<adjusted ? ceilingV : adjusted) : NAN; // A cold bank cannot raise the manufacturer's maximum.
    } // Leave native charger compensation and memory alone.
    bool same(const ChargeProfile &other) const { // Restart qualification when any boundary or elapsed-time choice changes.
      return ceilingV==other.ceilingV && resumeV==other.resumeV && absorptionV==other.absorptionV && floatV==other.floatV && coefficient==other.coefficient && chargedV==other.chargedV && tailA==other.tailA && qualifyS==other.qualifyS && intervalDays==other.intervalDays; // Ignore compiler padding.
    } // Compare settings, never uninitialized bytes.
  }; // One optional curve per supported chemistry.
  static constexpr unsigned profileCount=5; // Match the five choices in Battery setup.
  ChargeProfile chargeProfiles[profileCount]{}; // An empty bank retains its established control thresholds.
  static const char *profileKey(unsigned i) { // Share one stable spelling between card, API and automation.
    static const char *const choices[]={"lifepo4","flooded","agm","gel","custom"}; // Chemistry is selected by the owner, never inferred from a device name.
    return i<profileCount ? choices[i] : ""; // Unknown names are rejected on input.
  } // End chemistry lookup.
  unsigned profileIndex() const { // Find the selected chemistry without relying on pointer identity.
    for (unsigned i=0;i<profileCount;++i) if (!strcmp(batteryChemistry,profileKey(i))) return i; // Match the stored choice exactly.
    return profileCount; // Distinguish invalid data from the lithium entry.
  } // End profile selection.
  const ChargeProfile &chargeProfile() const { // Expose only the selected chemistry to control code.
    static const ChargeProfile empty{}; const unsigned i=profileIndex(); // Protect readers while a candidate is being validated.
    return i<profileCount?chargeProfiles[i]:empty; // Never borrow another chemistry's setpoints.
  } // End active settings.
  uint16_t chargerCeilingCv(unsigned field=2) const { // Explicit device writes still require a configured maximum.
    const uint16_t global=chargeVoltage.batteryMaxCv; const auto &p=chargeProfile(); // The independent installation ceiling remains authoritative.
    if (!p.configured()) return global; // Keep existing behavior for older installations.
    const float base=field==0 ? p.absorptionV : field==1 && p.floatV>0 ? p.floatV : p.ceilingV; // Enforce the specified base setpoint for each charger field.
    const uint16_t local=static_cast<uint16_t>(floorf(base*100.0f+0.0003f)); // Round down rather than exceed a profile limit.
    return global && global<local ? global : local; // Honor the stricter configured maximum.
  } // End charger write limit.
  struct CabinProfile { // Persist only the owner's thermostat selections. No hardware assignment is implied.
    uint8_t outputChannel = 0; // An inside sensor alone never assigns a physical furnace relay.
    char mode[7] = "off"; // Old cards and empty installations make no heat request.
    float targetC = NAN, freezeC = NAN, differentialC = NAN; // Distinguish unset values from a real zero-degree setting.
    uint16_t minimumOnS = 0, minimumOffS = 0; // Zero means the equipment timing has not been supplied.
    bool valid() const { // Apply identical limits for file restores and dashboard edits.
      const bool automatic = !strcmp(mode,"auto"), freeze = !strcmp(mode,"freeze"); // Freeze uses an independent threshold.
      if (outputChannel > 8 || (!automatic && !freeze && strcmp(mode,"off"))) return false; // Refuse an unfamiliar policy.
      auto tenths = [](float v, float low, float high) { return isnan(v) || (isfinite(v) && v>=low && v<=high && fabsf(v*10.0f-roundf(v*10.0f))<0.001f); }; // Keep sensor resolution.
      if (!tenths(targetC,-40,85) || !tenths(freezeC,-40,85) || !tenths(differentialC,0.1f,125)) return false; // Match the environmental sensor range.
      if (freezeC>targetC || targetC-differentialC < -40.0f || freezeC-differentialC < -40.0f) return false; // Every configured lower threshold must be measurable.
      return !(automatic||freeze) || (isfinite(freeze?freezeC:targetC) && isfinite(differentialC) && minimumOnS && minimumOffS); // Off permits a partial profile.
    } // End cabin policy validation.
    bool configured() const { return outputChannel || strcmp(mode,"off") || isfinite(targetC) || isfinite(freezeC) || isfinite(differentialC) || minimumOnS || minimumOffS; } // Keep empty cards free of optional equipment settings.
  } furnace; // This profile is independent from the JBD battery heater.
  char SmartSolar30Mac[SMARTSOLAR30_COUNT][18] = {}; // Keep the commissioned SmartSolar30 BLE identities.
  char SmartSolar30KeyHex[SMARTSOLAR30_COUNT][33] = {}; // Keep the commissioned SmartSolar30 advertisement keys.
  char SmartSolar30PairingPin[7] = {}; // Owner-supplied pairing credential, distinct from the advertisement key.
  char SmartSolar30VeSerial[SMARTSOLAR30_COUNT][24] = {}; // Keep the commissioned SmartSolar30 VE.Direct serials.
  char jbdMac[18] = {}; // Pair only the JBD address supplied by this installation.
  char jbdHardwareId[32] = {}; // Require the hardware identity recorded for this battery.
  uint8_t jbdSoftwareVersion = 0; // An empty installation has no proven software revision.
  char wifiSsid[33] = {}; // Start with wired setup until this installation saves a station network.
  char wifiPassword[65] = {}; // Load this installation's credentials only from its own settings.
  char TriStar60Ip[16] = {}; // Keep the independent TriStar60 network address empty until commissioned.
  uint16_t TriStar60Port = 502; // Keep the independent TriStar60 Modbus port.
  char ProStar40UsbIdentity[40] = {}; // Keep the UMC-1 descriptor or serial identity empty until enumerated.
  uint32_t ProStar40UsbBaud = 9600; // Keep the UMC-1 Modbus RTU baud rate explicit.
  uint8_t inverterOutputChannel = PinMap::INVERTER_REMOTE; // RO1 - maintained inverter remote contact.
  TransferHardware transfer; // Require positive identification before using a legacy command or either new output.
  bool validTransferMap() const { // Validate after registry projection has supplied the source A channel.
    if (!transfer.valid()) return false; // Never accept incomplete or mixed hardware.
    if (!transfer.dual()) return true; // Existing legacy feedback choices remain supported.
    return !atsTransferAssistOutputChannel && !atsUseOutputVoltageFeedback && aAcPresentInputChannel && bAcPresentInputChannel && // Require separate source measurements.
        atsPositionAInputChannel && atsPositionBInputChannel && camperAcPresentInputChannel; // Require both position indicators plus the output sense.
  } // End transfer map validation.
  uint8_t atsTransferAssistOutputChannel = PinMap::ATS_B_TO_A_TRANSFER_ASSIST; // RO2 - momentary CENYB B-to-A control-power assist.
  bool atsTransferAssistOutputActiveHigh = PinMap::OUTPUT_ACTIVE_HIGH;
  uint8_t acChargerOutputChannel = PinMap::AC_CHARGER_SSR_ENABLE; // RO3 - VEVOR AC charger SSR.
  bool acChargerOutputActiveHigh = PinMap::OUTPUT_ACTIVE_HIGH;
  uint8_t camperDcMasterOutputChannel = PinMap::CAMPER_DC_MASTER; // RO4 - Camper DC Loads master.
  bool camperDcMasterOutputActiveHigh = PinMap::OUTPUT_ACTIVE_HIGH;
  int8_t camperDcMode = 0; // -1 Off, 0 Auto, 1 On, 2 Auto disabled (hold current output); not a raw bypass.
  int8_t inverterManualMode = 0; // Retain an explicit normal On/Off selection independently of the transient actuator.
  uint8_t fanOutputChannel = PinMap::CABINET_FAN; // RO5 - cabinet fan.
  bool fanOutputActiveHigh = PinMap::OUTPUT_ACTIVE_HIGH;
  uint8_t renogyOutputChannel = PinMap::RENOGY_ENABLE; // RO6 - Renogy DC-to-DC enable.
  uint8_t generatorOutputChannel = PinMap::GENERATOR_START; // RO7 - generator start/run.
  uint8_t spareOutputChannel = PinMap::SPARE_OUTPUT; // RO8 - spare.
  char relayOutputNames[8][32] = {}; // Optional persistent owner labels for RO1-RO8; logical functions remain separate.
  uint8_t surplusHeatingChannel = 0; // No dedicated water-heating relay exists in the final v1.9.5 map.

  uint8_t aAcPresentInputChannel = PinMap::A_AC_PRESENT; // DI1 - Source A actually producing AC.
  bool aAcPresentInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  bool inverterFeedbackEnabled = true; // Source A sensing is part of the final instrumentation set.
  uint8_t bAcPresentInputChannel = PinMap::B_AC_PRESENT; // DI2 - external line/generator Source B available.
  bool bAcPresentInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  uint8_t atsPositionAInputChannel = PinMap::ATS_POSITION_A; // DI3 - CENYB physically on Source A.
  bool atsPositionAInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  uint8_t atsPositionBInputChannel = PinMap::ATS_POSITION_B; // DI4 - CENYB physically on Source B.
  bool atsPositionBInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  bool atsUseOutputVoltageFeedback = false; // Explicit opt-in; preserve existing position-contact installations.
  bool atsAutomaticAPriority = false; // Commissioned ATS in physical Auto; calculation, not position feedback.
  uint8_t camperAcPresentInputChannel = 0; // Optional camper-output voltage relay, not a source or position contact.
  bool camperAcPresentInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  uint8_t vehiclePowerAvailableInputChannel = PinMap::VEHICLE_POWER_AVAILABLE; // DI5 - truck/vehicle source available.
  bool vehiclePowerAvailableInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  uint8_t generatorRunningInputChannel = PinMap::GENERATOR_FEEDBACK; // DI6 - generator run feedback.
  bool generatorFeedbackEnabled = true;
  bool generatorRunningInputActiveLow = PinMap::INPUT_ACTIVE_LOW;
  uint8_t spareInput1Channel = PinMap::SPARE_INPUT_1;
  uint8_t spareInput2Channel = PinMap::SPARE_INPUT_2;

  uint32_t atsNaturalTransferGraceMs = 1000UL; // Give the CENYB a short chance to transfer normally before using assist.
  uint32_t atsTransferTimeoutMs = 5000UL; // Automatic assist deadline; raw Controls -> Outputs ON deliberately bypasses policy.
  bool automationOutputsActiveHigh = PinMap::OUTPUT_ACTIVE_HIGH; // Electrical polarity for automation-owned outputs.
  OperatingMode operatingMode = OperatingMode::ACTIVE; // Apply Active or Storage policy through common managers.
  float activeSocTargetPct = 100.0f; // Keep the ACTIVE-mode battery charge target explicit and configurable.
  float storageSocLowPct = 55.0f; // Base Storage charging starts at or below this percentage.
  float storageSocHighPct = 75.0f; // Base Storage charging stops at or above this percentage.
  uint32_t balanceStartMv = 15;
  uint32_t balanceClearMv = 5;
  uint32_t balanceDelaySeconds = 60;
  float storageSocCeilingPct = 80.0f; // Saved legacy ceiling, separate from the two switching thresholds.
  float criticalLoadShedSocPct = 5.0f; // Shed Camper DC Loads when critically low and no usable charge path exists.
  float criticalLoadRestoreSocPct = 15.0f; // Restore Camper DC Loads only after battery recovery hysteresis.
  float surplusHeatingMinimumW = 250.0f;
  float surplusHeatingEstimatedW = 0.0f; // Keep water-heater energy unknown until its actual load is configured or measured.
  bool surplusHeatingBatteryAssist = false; // Keep intentional post-balance battery use disabled until the owner enables it.
  float surplusHeatingMinimumSocPct = 60.0f; // Keep the lowest allowed SOC for intentional auxiliary heating discharge.
  float surplusHeatingMaximumBatteryC = 38.0f; // Keep the battery overtemperature cutoff for auxiliary heating.
  bool batteryHeaterControlEnabled = true; // Reserve the JBD heater policy until the owner reopens live wiring work.
  BatteryHeaterMode batteryHeaterMode = BatteryHeaterMode::AUTOMATIC; // Keep the persisted JBD heater policy mode.
  float batteryHeaterStartC = 5.0f; // Start when either selected preheat probe reaches this temperature.
  float batteryHeaterStopC = 10.0f; // Retain the saved automatic warmest-probe cutoff.
  float batteryHeaterTargetC = 10.0f;
  float batteryHeaterMaximumC = 35.0f; // Keep the independent battery-heater overtemperature cutoff.
  float batteryHeaterEstimatedW = 108.0f; // Retain the old settings record for import compatibility only.
  bool inverterShuntEnabled = false; // Keep the future inverter branch disabled until its second SmartShunt is installed.
  char inverterShuntMac[18] = {}; // Preserve the future second SmartShunt identity without inventing AC telemetry.
  char inverterShuntKeyHex[33] = {}; // Preserve the future second SmartShunt key without exposing it.
  bool generatorInstalled = false; // Keep optional generator presence separate from its command and feedback state.
  bool generatorAutomaticEnabled = true; // Auto on boot; installation, mode and battery gates still apply.
  int8_t generatorManualMode = 0; // -1 Stop, 0 no manual request, 1 Start.
  bool generatorSocConfigured = false; // Optional explicit generator targets; preserve legacy policy until selected.
  float generatorStartSocPct = NAN;
  float generatorRecoverySocPct = NAN;
  GeneratorInterface generatorInterface = GeneratorInterface::CONTACT; // Keep the remote-start electrical behavior configurable.
  bool generatorCommandActiveHigh = true; // Define the logical generator-output command polarity.
  uint32_t generatorStartTimeoutMs = 60000UL; // Bound time waiting for running feedback.
  uint32_t generatorStopTimeoutMs = 30000UL; // Bound time waiting for stopped feedback.
  uint32_t generatorWarmupMs = 60000UL; // Allow generator stabilization before charger attribution.
  uint32_t generatorCooldownMs = 180000UL; // Keep the generator loaded only for the configured cooldown.
  uint32_t generatorMinimumRuntimeMs = 600000UL; // Prevent short automatic runs.
  uint32_t generatorMinimumOffMs = 300000UL; // Prevent immediate automatic restarts.
  uint32_t generatorRestartLockoutMs = 600000UL; // Hold off after a failed start.
  float fanOnC = 45.0f; // Auto uses Cabinet when configured, otherwise the hottest fresh battery or controller measurement.
  float fanOffC = 38.0f; // The lower threshold prevents chatter. Automatic stop also requires two verified minutes on.
};

struct RadioSignal { // Preserve a measured radio signal and its observation age.
  int16_t rssiDbm = 0; // Store received signal strength in dBm without converting it to location.
  uint32_t sampleMs = 0; // Record when this exact advertisement was observed.
  bool valid = false; // Keep an unseen device distinct from a weak signal.
  void set(int nextRssiDbm) { rssiDbm = static_cast<int16_t>(nextRssiDbm); sampleMs = millis(); valid = true; }
};

struct ModularDeviceRecord { // Define one optional user-configured controller record in the existing settings model.
  bool used = false; // Keep an unused record distinct from a disabled installed device.
  bool enabled = true; // Keep the user-selected service state separate from live health.
  char id[24] = {}; // Keep the stable API and runtime identifier.
  char name[48] = {}; // Keep the user-visible device label.
  char type[32] = {}; // Keep the implemented driver/device type separate from the display name.
  char role[32] = {}; // Keep installation meaning separate from device identity and type.
  char icon[16] = "solar"; // Store the owner-selected approved icon with the device.
  ModularDeviceFamily family = ModularDeviceFamily::MORNINGSTAR; // Keep the product family explicit.
  ModularDeviceTransport transport = ModularDeviceTransport::ETHERNET; // Keep the requested live transport explicit.
  uint8_t modbusUnitId = 1; // Preserve each Morningstar UMC-1 RTU address; legacy ProStar40 records remain unit 1.
  char address[48] = {}; // Keep the MAC address, network peer, or USB identity.
  char keyHex[33] = {}; // Preserve an optional Victron encrypted-advertisement key.
  char jbdHardwareId[32] = {}; // Bind the control identity to this Bluetooth peer.
  uint8_t jbdSoftwareVersion = 0; // A blank revision authorizes monitoring only.
  char pairingPin[7] = {}; // Preserve the per-device six-digit SmartSolar private-session credential.
  char serial[24] = {}; // Preserve an optional VE.Direct or vendor serial identity.
  float shuntRatingA = 0.0f; // Preserve an entered SmartShunt rating; zero means unknown and never becomes a default limit.
  bool shuntReversed = false; // Preserve the per-instance current orientation without affecting SOC fields.
  int8_t controlMode = 0; // Local charger policy override; persisted separately from the binary registry layout.
  uint16_t displayOrder = UINT16_MAX; // Presentation only; never changes transport or control iteration order.
};


struct ChargerSelection { // Carry an isolated request through the existing settings transaction.
  char id[sizeof(ModularDeviceRecord::id)]{}; // Use the configured device identity across registry reallocations.
  int8_t previous=0, requested=0; // Validate the hold that was present when the operator acted.
  bool matches(const ModularDeviceRecord &item) const { // Recheck the owner after any period without the state lock.
    return item.used && item.enabled && !strcmp(id,item.id) && item.controlMode==previous; // Never release a different hold or a disabled device.
  } // The settings fingerprint covers the rest of the device configuration.
  template<class Devices> bool stage(Devices &devices) const { // Modify a detached candidate only.
    if(!id[0])return true; // Ordinary settings saves do not carry a charger edit.
    for(size_t i=0;i<devices.size();++i){ // Search only the captured registry.
      auto &item=devices.data()[i]; // No pointer into the live vector escapes the state lock.
      if(matches(item)){item.controlMode=requested;return true;} // Project the same intent at capture and before publication.
    } // Removed or replaced devices cannot acquire permission.
    return false; // Refuse an obsolete selection.
  } // Drivers keep reading the prior hold while the SD card is busy.
}; // One synchronous save owns the proposed change.

/* Secret-free Wi-Fi lifecycle state is shared with the API and workstation
 * health checks. Times are boot-local milliseconds; the reason code/name come
 * directly from the Arduino-ESP32 disconnect event and never contain the SSID
 * password or BSSID. */
struct WifiDiagnostics { // Define the shared wifi diagnostics data layout.
  uint32_t attemptCount = 0; // Connection attempts since boot.
  uint32_t disconnectCount = 0; // Disconnect events observed since boot.
  uint32_t lastAttemptMs = 0; // Monotonic time of the last station attempt.
  uint32_t lastTransitionMs = 0; // Monotonic time of the latest network state change.
  uint32_t lastGotIpMs = 0; // Last successful address acquisition in milliseconds since boot.
  char profileChange[28] = "unchanged"; // Report a profile trial or recovery without exposing credentials.
  uint16_t lastDisconnectReason = 0; // Driver reason code for the last lost station link.
  char lastDisconnectReasonName[40] = "NONE"; // Human-readable equivalent of the disconnect reason.
};

struct OtaDiagnostics { // Keep OTA service state observable after USB serial access disappears.
  bool serviceOnline = false; // Report whether the local network update service is listening.
  bool updateActive = false; // Report whether an image transfer is currently in progress.
  uint8_t progressPercent = 0; // Preserve bounded transfer progress for Wi-Fi diagnostics.
  uint8_t lastError = 0; // Preserve the Arduino OTA error code after a failed transfer.
  char state[24] = "waiting-network"; // Name the current update state without implying success.
};

/* Fresh measured-bus terms used to calculate the transitional no-comms
 * ProStar40 or GPIO-indicated Renogy contribution. */
struct PowerBalanceState { // Define the shared power balance state data layout.
  TimedValue directSolarPowerW; // Keep the summed fresh direct-controller output power.
  TimedValue calculatedRenogyPowerW; // Estimated vehicle contribution, separate from directly measured solar.
  TimedValue calculatedAcChargerPowerW; // Keep inferred AC Charger contribution separate from Source B availability.
  TimedValue calculatedGeneratorPowerW; // Keep generator-associated AC Charger contribution separate from non-generator Source B.
  TimedValue calculatedNaturalPowerW; // Keep the combined natural-source contribution without inventing a split.
  TimedValue learnedRenogyPowerW; // Keep the latest natural DC-to-DC transition result.
  TimedValue learnedAcChargerPowerW; // Keep the latest measured AC Charger transition result.
  TimedValue learnedGeneratorPowerW; // Keep the latest natural generator transition result.
  char naturalSourceAttribution[16] = "unknown"; // Keep unknown, renogy, ac_charger, generator, or combined explicit.
  MeasurementQuality quality = MeasurementQuality::UNKNOWN; // Keep the quality of the current reconciliation.
};

/* Local GPIO state owns cabinet I/O. Output readback confirms only
 * the commanded pin level; physical fan presence needs future tach/current
 * feedback and is never inferred. */
struct LocalIoState { // Define the shared local io state data layout.
  std::array<bool, 8> inputRawHigh{}; // Preserve every physical isolated-input sample before polarity or debounce.
  std::array<bool, 8> inputDebouncedHigh{}; // Preserve every stable isolated-input state.
  std::array<bool, 8> inputCandidateHigh{}; // Track each pending stable input value independently.
  std::array<bool, 8> inputDebouncedKnown{}; // Keep validity separate from the value for every input.
  std::array<uint8_t, 8> inputStableSamples{}; // Debounce each isolated input independently.
  std::array<bool, 8> outputRequestedHigh{}; // Preserve the electrical level requested for every output.
  std::array<bool, 8> outputLatchHigh{}; // Preserve the TCA9554 output-register readback separately.
  std::array<bool, 8> outputPinHigh{}; // Preserve the TCA9554 input-register physical pin level separately.
  bool outputLatchKnown = false; // Mark the complete output-register sample valid only after a full read.
  uint32_t relaySampleMs = 0; // Record only complete pin and latch reads for contactor supervision.
  bool outputPinsKnown = false; // Mark the complete input-register sample valid only after a full read.
  bool fanCommandOn = false; // Requested logical output, independent of relay polarity.
  bool fanPinKnown = false; // Only true for verified output feedback.
  bool fanMismatch = false; // A known relay latch differs from the requested physical level.
  uint32_t fanMinimumRemainingMs = 0; // Explain a verified output held through the minimum run interval.
  bool vehiclePowerAvailableKnown = false; // Whether a vehicle input can be interpreted.
  bool vehiclePowerAvailable = false; // Vehicle supply indication after polarity and debounce.
  uint32_t vehiclePowerSampleMs = 0; // Time of the last interpreted vehicle signal.
  bool generatorRunningKnown = false; // Keep generator feedback validity separate from its command state.
  bool generatorRunning = false;
  uint32_t generatorSampleMs = 0;
  bool aAcPresentKnown = false; // Source A voltage-sense evidence.
  bool aAcPresent = false;
  uint32_t aAcPresentSampleMs = 0;
  bool bAcPresentKnown = false; // Source B voltage-sense evidence.
  bool bAcPresent = false;
  uint32_t bAcPresentSampleMs = 0;
  bool atsPositionBKnown = false; // CENYB B-position auxiliary evidence.
  bool atsPositionB = false;
  uint32_t atsPositionBSampleMs = 0;
  bool atsPositionAKnown = false; // CENYB A-position auxiliary evidence.
  bool atsPositionA = false;
  uint32_t atsPositionASampleMs = 0;
  bool camperAcPresentKnown = false;
  bool camperAcPresent = false;
  uint32_t camperAcPresentSampleMs = 0;
};

enum class AcSourceAvailability : uint8_t { UNKNOWN, UNAVAILABLE, AVAILABLE };
enum class AcTransferPosition : uint8_t { UNKNOWN, NEITHER, INVERTER, LINE_POWER, CONFLICT }; // Preserve the position ordering used by both transfer designs.

struct ContactorSequence { // One open-transition owner for manual and automatic source requests.
  struct InputWindow { // Preserve interruptions between decisions even if the signal returns to its old level.
    uint8_t raw = 0, valid = 0, stable = 0, qualified = 0, changed = 0; // Bits represent inverter, Line Power, output and the two positions.
    void observe(bool filtered, uint8_t active, uint8_t known) { // Keep control evidence independent of diagnostic retention.
      if (filtered) { changed |= qualified & ~known; stable = active; qualified = known; return; } // Keep a lost qualification visible even if it recovers between calls.
      changed |= (raw ^ active) | (valid ^ known); // Remember a brief excursion until the next transfer decision.
      raw = active; valid = known; // Keep the current level for comparison with filtered feedback.
    } // A return edge cannot erase an earlier change.
    uint8_t pending() const { return (changed | (raw ^ stable) | ~(valid & qualified)) & 0x1fU; } // Require five known and matching indications.
    bool accepted = false; // Wait for a complete control decision before allowing charging.
    uint8_t take() { const uint8_t result = pending(); changed = 0; accepted = result == 0; return result; } // Retain the last decision until the next sampling window.
    bool ready() const { return accepted && !pending(); } // A new edge blocks charging immediately, even before the next decision.
  } inputs; // Reinitializing the transfer controller also clears prior proof.
  struct Timing { // Internal equipment validation data, never operator controls.
    uint32_t stabilize, releaseLimit, openInterval, pickupLimit; // Line Power qualification, release deadline, both-open hold and pickup deadline.
    uint32_t inverterStabilize = 5000UL; // Qualify inverter AC independently of the Line Power input.
    constexpr bool valid() const { // Reject missing intervals and deadlines outside wrap-safe millisecond arithmetic.
      return stabilize && releaseLimit && openInterval && pickupLimit && inverterStabilize && // No stage can be skipped with a zero timer.
          ((stabilize | releaseLimit | openInterval | pickupLimit | inverterStabilize) < 0x80000000UL); // Keep unsigned elapsed comparisons within a half-cycle.
    } // Timing validity does not assert that a contact moved.
  }; // End timing requirements.
  struct Sample { // All observations must be fresh and interpreted using configured input polarity.
    bool fresh, inverter, linePower, inverterClosed, linePowerClosed, outputLive, relayMatches, inhibit; // Keep source availability separate from output and contact state.
    uint8_t unsettled = 0; // Prevent older filtered readings from qualifying a transition.
    bool inverterPermitted = false; // AC may be present even with the remote off and battery discharge blocked.
    bool chargerReleased = false; // Require verified board output release before a planned change.
  }; // End input snapshot.
  enum class Step : uint8_t { LOCKED, OPENING, OPEN, QUALIFY, DEAD, PICKUP, SUPPLY, FAULT }; // Separate commanded and observed handoffs.
  Step step = Step::LOCKED; // Startup always begins with no permission to energize.
  AtsSource request = AtsSource::AUTO; // Never restore a manual transfer after reboot.
  bool inverterRunRequested = false; // A fresh explicit selection owns a temporary startup demand, never an inverter setting.
  AtsSource missedSource = AtsSource::OFF; // Retain the last timed-out command for inspection after the output drops.
  uint8_t pickupEvidence = 0, missedEvidence = 0; // Bits 0 and 1 indicate position and output observed in qualified samples.
  uint32_t faultSequence = 0; // Bind acknowledgement to one transfer event within the current boot.
  uint32_t releasedSinceMs = 0; // A full interval of clean, idle samples is required after the fault.
  uint32_t lastReleasedMs = 0; // An interruption invalidates the entire observed interval.
  bool restartSaveFailed = false; // Retry a requested preference after a partially completed settings publication.
  AtsSource command = AtsSource::OFF; // Only INVERTER, LINE_POWER or OFF can reach the driver.
  AtsSource pending = AtsSource::OFF; // Freeze the incoming source through the open interval.
  AtsSource confirmed = AtsSource::OFF; // Requires matching position, available source and live output.
  AtsSource pickupRequest = AtsSource::OFF; // Detect an operator change while the requested contactor is moving.
  uint32_t since = 0; // Unsigned differences tolerate millis rollover.
  const char *reason = "Waiting for commissioning"; // Never infer an active source from a saved setting.
  void enter(Step next, uint32_t now, const char *why); // Timestamp one phase change.
  void trip(uint32_t now, const char *why); // Drop both requests and preserve a fault.
  void advance(uint32_t now, const Sample &s, const Timing &t); // Evaluate one coherent sample.
}; // End contactor sequence.

static constexpr ContactorSequence::Timing installedTransferTiming{ // Dual-contactor deadlines in milliseconds, separate from the legacy transfer policy.
  1000UL, // Qualify Line Power for one second. Inverter AC has its own five-second interval.
  1000UL, // Maximum wait for the outgoing position and camper voltage to clear.
  500UL, // Hold both contacts and camper AC continuously open for half a second after verified release.
  1000UL // Owner-selected maximum wait for settled contact position and camper AC after a pickup request.
}; // The selected intervals describe controller behavior, not measured equipment limits.
static_assert(installedTransferTiming.valid() && installedTransferTiming.stabilize >= 1000UL && installedTransferTiming.inverterStabilize >= 5000UL && // Require both source qualification intervals in the actual release.
    installedTransferTiming.openInterval >= 500UL && installedTransferTiming.releaseLimit == 1000UL && installedTransferTiming.pickupLimit == 1000UL, // Protect the full break and both feedback deadlines.
    "Dual transfer timing does not meet the configured operating limits"); // Reject an inconsistent production profile at compile time.
struct AtsState { // Only the selected hardware owner can operate.
  ContactorSequence pair; // Keep transfer progress in volatile state, separate from legacy assist flags.
  bool releaseUnverified = false; // Retry a failed off transaction without retrying pickup.
  AtsSource confirmedSource = AtsSource::OFF; // Position contacts OR exclusive live source plus live camper output.
  AtsPhase phase = AtsPhase::OFF; // OFF/OPENING/CLOSING/CONFIRMED/FAULT describe observation/assist progress.
  bool assistActive = false; // RO2 is transient and never restored from persistence.
  bool assistReleasePending = false;
  bool attemptUsed = false; // One automatic assist per real source-state event, never timed retries.
  bool assistAttempted = false; // A dropout cannot rearm an already attempted physical transfer.
  bool sourceStateKnown = false;
  bool lastAAvailable = false;
  bool lastBAvailable = false;
  bool returnToBPending = false;
  bool returnToBFailed = false; // Keep A alive after one failed return instead of bouncing.
  bool rawAssistOverride = false;
  uint32_t aPresentSinceMs = 0;
  uint32_t returnToBSinceMs = 0;
  bool fault = false;
  bool outputAcValid = false; // Fresh configured output-voltage relay or PZEM voltage; never current alone.
  float outputVoltageV = NAN;
  uint32_t outputSampleMs = 0;
  uint32_t bLossSinceMs = 0;
  uint32_t assistStartedMs = 0;
  char reason[128] = "CENYB ATS observation starting";
};

struct InverterRemoteState {
  bool lowSocHeld = false; // Share the existing cutoff and restart hysteresis with the transfer decision.
  bool outputKnown = false;
  bool outputRequestedOn = false;
  bool pulseActive = false;
  uint32_t pulseStartedMs = 0;
  uint32_t pulseDurationMs = 0;
  uint8_t pulseOutputChannel = 0;
  bool pulseOutputActiveHigh = true;
  bool pulseAwaitingFeedback = false;
  uint32_t feedbackWaitStartedMs = 0;
  bool feedbackWaitActive = false;
  bool feedbackFailureNotified = false;
  bool targetKnown = false;
  bool targetOn = false;
  bool feedbackFresh = false;
  bool feedbackOn = false;
  char reason[128] = "Inverter remote interface is not configured";
};

/* Direct charger commands are transport-owned. The board output latch is used
 * only for local loads and generator I/O; it never switches a solar charger. */
struct SolarAutomationState { // Define the shared solar automation state data layout.
  bool surplusHeatingCommandOn = false;
  bool surplusHeatingChannelKnown = false;
  bool safeAuthority = false; // True only when current battery measurements permit the charging policy.
  uint32_t lastTransitionMs = 0; // Monotonic time of the last automatic solar transition.
  char action[48] = "Waiting for battery readings"; // Keep the initial action descriptive without assigning authority to one battery monitor.
  char reason[128] = "Fresh JBD telemetry is required"; // Explain why automatic charging changed or is held.
};

struct GeneratorState { // Define the generator command and feedback state separately.
  GeneratorPhase phase = GeneratorPhase::OFF; // Keep the sequencing phase visible.
  bool commandOn = false; // Keep the RO7 command state separate from actual running feedback.
  bool runningKnown = false; // Keep DI3 feedback validity explicit.
  bool running = false; // Keep actual generator feedback separate from the command.
  bool pulseActive = false; // Keep a pulse-interface transition active until its output pulse ends.
  bool automaticRequest = false; // Keep the policy request visible.
  bool recoveryTargetReached = false; // Remember the configured recovery crossing until an automatic run stops.
  bool manualRequest = false; // Keep a manual start request visible.
  bool fault = false; // Keep timeout and sequencing faults latched until a stop/reset path.
  bool acSourceUnavailable = false; // Keep a generator-running-without-Source-B-AC condition separate from run feedback.
  uint32_t commandSinceMs = 0; // Keep the current command transition time.
  uint32_t runningSinceMs = 0; // Keep the confirmed runtime start.
  uint32_t lastStoppedMs = 0; // Keep restart-lockout timing.
  uint32_t runtimeMs = 0; // Keep accumulated runtime for the current run.
  uint32_t pulseSinceMs = 0; // Keep the pulse-interface output start time.
  float characterizedPowerW = NAN; // Keep the latest generator step result.
  char reason[96] = "Stopped"; // Keep the owner-visible start/stop reason.
};

struct NaturalSourceObservation { // Define one naturally occurring external-source transition measurement.
  bool active = false; // Keep the last stable source state.
  bool pending = false; // Keep the settling procedure state.
  uint32_t transitionMs = 0; // Keep the transition timestamp.
  uint32_t settledMs = 5000UL; // Keep the electrical settling interval.
  float preNetSourceW = NAN; // Keep the synchronized pre-transition bus residual.
  float postNetSourceW = NAN; // Keep the synchronized post-transition bus residual.
  float deltaW = NAN; // Keep the compensated source step result.
  float confidence = 0.0f; // Keep result confidence separate from source state.
  MeasurementQuality quality = MeasurementQuality::UNKNOWN; // Keep provenance for the natural transition result.
  uint32_t lastTestEpoch = 0; // Keep the wall-clock timestamp when available.
  uint32_t count = 0; // Keep accepted transition count.
  char result[96] = "No transition measured"; // Keep the latest owner-visible result.
};

struct EnergyCounters { // Define rolling energy counters in watt-hours.
  float TriStar60Wh = 0; // Keep direct TriStar60 energy under the canonical controller name.
  float SmartSolar30Wh = 0; // Keep direct SmartSolar30 energy under the canonical controller name.
  float ProStar40Wh = 0; // Keep direct ProStar40 energy under the canonical controller name.
  float totalSolarWh = 0; // Keep total solar energy.
  float batteryChargeWh = 0; // Keep whole-bank charging energy.
  float batteryDischargeWh = 0; // Keep whole-bank discharge energy.
  float dcLoadWh = 0; // Keep camper DC-load energy.
  float inverterAcLoadWh = 0; // Keep future inverter branch energy.
  float renogyWh = 0; // Keep DC-to-DC energy.
  float acChargerWh = 0; // Keep inferred AC Charger energy.
  float generatorWh = 0; // Keep generator-associated charging energy.
  float heaterWh = 0; // Keep the JBD heater estimate until direct current is available.
  uint32_t storageCycleEpoch=0; // Retain the last lithium maintenance cycle with the bank's measured counters.
  char storageMonitor[48]{}; // Bind the schedule to the actual instrument across reconnects and replacements.
  float surplusHeatingWh = 0; // Keep DO5 water-heating energy.
  uint32_t lastUpdateMs = 0; // Keep counter integration timing.
};

struct ControlResult { // Define the shared control result data layout.
  bool accepted = false; // The requested operation passed validation.
  bool acknowledged = false; // The operation received an acknowledgement.
  bool readbackMatched = false; // Readback matched the request separately from acceptance.
  String requestId; // Correlates a reply with the originating dashboard request.
  String message; // Outcome or reason for refusal.
  int8_t settingsSaved = -1; // -1: no settings save attempted, 0: not confirmed, 1: checked persistence.
  String settingsError; // Non-secret save failure; independent of physical equipment readback.
};

struct RelayOverrides { // Temporary manual control belongs to the live page, never to the saved installation.
  static constexpr uint32_t timeoutMs=12000; // Three missed four-second updates return the outputs to normal operation.
  struct Request { // Separate ownership allows independent local and VPN pages to release only their own requests.
    char owner[25]={}; // The page sends a new 24-character identifier each time it takes control.
    const char *role=""; // Static assignment name at the time of the switch action.
    uint32_t touched=0; // Unsigned elapsed time continues across the millisecond rollover.
    int8_t mode=0; // Minus one is Off, zero follows equipment control, one is On.
    bool ownedBy(const char *id) const { return mode && id && !strcmp(owner,id); } // An older page cannot release a replacement request.
    bool expired(uint32_t now) const { return mode && uint32_t(now-touched)>=timeoutMs; } // Normal dashboard reads never renew manual operation.
  }; // End one temporary assignment.
  Request rows[8]{}; // Match the eight physical outputs without fixing an appliance to a number.
  bool contactorReturned=false; // Reconcile a released contactor with the automatic sequence even after a quick tap between control samples.
  uint32_t revision=1; // Reject a late click after release, reassignment or another operator's command.
  static bool validId(const char *id){ // Bound identifiers before comparing or copying them.
    return id && strlen(id)==24 && strspn(id,"0123456789abcdef")==24; // Use the same format from a browser or a remote control client.
  } // End owner validation.
  int8_t mode(uint8_t channel) const {return channel && channel<=8 ? rows[channel-1].mode : 0;} // Zero means unassigned.
  int8_t effective(uint8_t channel,int8_t normal) const {const auto value=mode(channel);return value?value:normal;} // Read through to the saved policy on release.
  bool vehicleEnable(uint8_t output,bool known,bool present) const { // The truck input reports available power, not the level of the separately wired enable terminal.
    return known && (present || (mode(output)>0 && !strcmp(rows[output-1].role,"renogy-enable"))); // Only a live temporary enable can operate the terminal without normal vehicle demand.
  } // Unknown wiring state never grants a vehicle start.
  void set(uint8_t channel,int8_t mode,const char *role,const char *id,uint32_t now){ // Called only after checking the equipment assignment.
    if(!channel || channel>8)return; // A disconnected role has no terminal.
    auto &row=rows[channel-1];row=Request{}; // A later command takes over that output alone.
    if(mode){row.mode=mode;row.role=role;row.touched=now;memcpy(row.owner,id,24);} // Retain no credentials or saved setting.
    ++revision; // A previous view can no longer issue a delayed change.
  } // End request replacement.
  bool renew(const char *id,uint32_t now){ // Only an active owner can extend an existing override.
    bool found=false; // A lost or expired switch requires a new user action.
    for(auto &row:rows)if(row.ownedBy(id)&&!row.expired(now)){row.touched=now;found=true;} // Never revive an expired request.
    return found; // Returns no control information about other pages.
  } // End heartbeat.
}; // End temporary controls.
static RelayOverrides relayOverrides; // Starts empty on every boot.
static void serviceRelayOverrides(uint32_t now,const char *leaving=nullptr); // Expire requests even when the browser cannot send a final message.
static String relayViewId(); // Bind each action to this boot and the last observed command revision.

struct AlarmRecord { // Define the shared alarm record data layout.
  uint32_t sequence = 0; // Sequence orders events captured in the same second.
  uint32_t epoch = 0; // UTC seconds when the clock was synchronized.
  uint32_t monotonicMs = 0; // Milliseconds since boot preserve ordering without UTC.
  char severity[12] = {}; // Event importance for filtering.
  char source[24] = {}; // Identity of the reporting subsystem or equipment.
  char message[128] = {}; // Bounded event description copied before queueing.
};

extern SolsticeWebServer webServer; // HTTP server owned by the web task.
extern Preferences preferences; // Legacy preferences used for commissioning and migration.
extern ControllerConfiguration controllerConfig; // Live configuration installed by the settings transaction.
extern BatteryState batteryState; // Battery measurements, protection state and feedback.
extern DcLoadMeterState dcLoadMeterState; // Readings from the configured DC load meter.
extern InverterLoadMeterState inverterLoadMeterState; // Keep the optional inverter SmartShunt branch separate from camper DC loads.
extern std::deque<PzemAcMeterState> pzemAcMeters; // Keep configured PZEM-016 instances dynamic and registry-owned.
extern std::deque<EnvironmentSensorState> environmentSensors; // Keep each configured climate sensor distinct from PZEM meters.
extern PowerBalanceState powerBalanceState; // Common signed power estimates used by Overview and logging.
extern std::array<NaturalSourceObservation, 3> naturalSourceObservations; // Keep natural Renogy, AC Charger, and generator step results.
extern LocalIoState localIoState; // Debounced inputs, relay readback and fan policy state.
extern AtsState atsState; // Keep ATS request, phase, and confirmed auxiliary state shared with API and controls.
extern InverterRemoteState inverterRemoteState;
extern SolarAutomationState solarAutomationState; // Requested solar policy and its current reason.
extern GeneratorState generatorState; // Generator sequence and independent running feedback.
extern EnergyCounters energyCounters;
extern std::deque<ControllerState> controllers; // Runtime records corresponding to configured charger identities.
extern size_t controllerCount; // Current number of runtime charger records.
extern SemaphoreHandle_t stateMutex; // Coordinates shared state between the control and HTTP tasks.
extern SemaphoreHandle_t historyStorageMutex; // Serialize History handle access with callback-triggered storage mutations.
extern bool wifiOnline; // Station connectivity independent of wired Ethernet.
extern bool ethernetOnline;
bool mdnsResponderOnline(); // Report the measured hostname responder state without exposing its internal lifecycle flag.
extern WifiDiagnostics wifiDiagnostics; // Station recovery counters used on the health page.
extern bool flashLoggingOnline; // Whether the selected logging volume accepts samples.
extern bool clockSynchronized; // Whether recorded timestamps have a valid clock basis.
extern uint32_t epochAtSync; // Reference UTC seconds at the last synchronization.
extern const char *controllerClockSource; // Report which source supplied the current wall clock.
extern bool networkTimeSeen; // Report a real network synchronization for this boot.
void applyControllerTime(uint32_t epoch, const char *source); // Install a validated UTC time against the monotonic clock.
extern bool sdCardOnline; // Keep removable-card mount validity separate from LittleFS fallback.
extern uint64_t sdCardBytes; // Keep removable-card capacity available to diagnostics.
extern bool rtcOnline; // Keep PCF85063 transport validity available to diagnostics.
extern bool rtcTimeValid; // Keep RTC time validity separate from network synchronization.

uint32_t systemEpoch(); // Return UTC seconds from the synchronized clock.
String isoTimestamp(uint32_t epoch); // Format a UTC timestamp for event display.
const char *healthText(DeviceHealth health); // Stable API labels for equipment health.
const char *stageText(ChargeStage stage); // Stable API labels for charging stages.
ControllerState *findController(const char *id); // Resolve an existing charger without adding one.
ControllerState *upsertController(const char *id, ChargerKind kind, const char *name); // Create or update a configured runtime identity.
void loadModularDevices(); // Restore optional controller records from the existing settings namespace.
void saveModularDevices(); // Persist optional controller records in the existing settings namespace.
const ModularDeviceRecord *findModularDevice(const char *id); // Find an optional record by stable identifier.
bool sameModularTransportIdentity(const ModularDeviceRecord &first, const ModularDeviceRecord &second); // Compare the complete configured transport identity without exposing credentials.
struct PreparedVictronRuntime; // Keep the Bluetooth runtime's prepared storage owned by the Victron module.
PreparedVictronRuntime *prepareVictronRuntime(const ModularDeviceRecord *records, size_t count); // Allocate the complete detached Bluetooth runtime before publishing settings.
void captureVictronRuntime(PreparedVictronRuntime *prepared, const ModularDeviceRecord *records, size_t count); // Preserve readings only for unchanged identities under the state mutex.
void swapVictronRuntime(PreparedVictronRuntime *prepared); // Exchange prepared Bluetooth runtime vectors under the state mutex.
void destroyVictronRuntime(PreparedVictronRuntime *prepared); // Release a detached Bluetooth runtime allocation.
struct PreparedMorningstarRuntime; // Keep prepared charger-protocol storage under the Morningstar module's ownership.
PreparedMorningstarRuntime *prepareMorningstarRuntime(const ModularDeviceRecord *records, size_t count); // Allocate detached charger polling and evidence capacity.
void captureMorningstarRuntime(PreparedMorningstarRuntime *prepared, const ModularDeviceRecord *records, size_t count); // Preserve unchanged charger state without allocation under the state mutex.
void swapMorningstarRuntime(PreparedMorningstarRuntime *prepared); // Exchange the prepared charger-protocol vectors under the state mutex.
void destroyMorningstarRuntime(PreparedMorningstarRuntime *prepared); // Release detached charger-protocol storage.
struct PreparedSolarCommands; // Keep prepared policy-command state under the solar automation module's ownership.
PreparedSolarCommands *prepareSolarCommands(const ModularDeviceRecord *records, size_t count); // Reserve every configured charger's policy-command slot before publication.
void captureSolarCommands(PreparedSolarCommands *prepared, const ModularDeviceRecord *records, size_t count); // Preserve confirmation only for unchanged charger identities under the state mutex.
void swapSolarCommands(PreparedSolarCommands *prepared); // Exchange the prepared command slots under the state mutex.
void destroySolarCommands(PreparedSolarCommands *prepared); // Release detached policy-command storage.
const ModularDeviceRecord *findModularBluetoothDevice(const char *address); // Find an enabled optional Victron Bluetooth identity.
const char *modularDeviceFamilyText(ModularDeviceFamily family); // Return the canonical family label.
const char *modularDeviceTransportText(ModularDeviceTransport transport); // Return the canonical transport label.
String modularDeviceTelemetrySource(const char *id); // Describe an optional configured transport without claiming live response.
DcLoadMeterState *configuredShuntMeter(const char *id); // Resolve measured state by physical instance ID.
void forgetAdditionalShunt(const char *id); // Clear removed or reconfigured telemetry.
String additionalShuntsJson(); // Publish per-instance shunt measurements.
String configuredVictronRadioSignalsJson(); // Publish signal evidence by enabled configured Victron identity.
String modularDevicesJson(); // Serialize optional records without returning private keys.
bool addModularDevice(const String &family, const String &name, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, String &error); // Validate and persist one optional record.
bool addModularDevice(const String &family, const String &name, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, const String &modbusUnitId, String &error); // Persist an explicit per-device Morningstar RTU address.
bool addModularDevice(const String &family, const String &name, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, const String &modbusUnitId, String &error, bool *applied, const float *ratingA = nullptr, const bool *reversed = nullptr, const char *jbdModel = nullptr, uint8_t jbdRevision = 0); // Report runtime acceptance separately from storage verification.
bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, String &error); // Edit user-facing instance fields without changing stable identity or driver routing.
bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &modbusUnitId, String &error); // Edit the RTU address without reinterpreting the device identity.
bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transport, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &modbusUnitId, String &error, bool *applied, const float *ratingA = nullptr, const bool *reversed = nullptr, const char *jbdModel = nullptr, uint8_t jbdRevision = 0); // Report runtime acceptance separately from storage verification.
bool removeModularDevice(const String &id, String &error); // Remove one optional record without changing commissioned code paths.
bool removeModularDevice(const String &id, String &error, bool *applied); // Report runtime acceptance separately from storage verification.
void rebuildControllerInventory(); // Rebuild runtime controller records after an optional add or removal.
void rebindVictronUsbControllerStates(); // Rebind retained USB charger pointers after a guarded inventory exchange.
void loadConfiguration(); // Read legacy installation settings only when migration requires it.
bool saveConfiguration(); // Report whether all configuration writes succeeded.
bool saveCurrentSettingsToCard(String &error, bool confirmedWifiChange = false); // Save the current settings through the single card-backed settings file.
bool saveIPhonePairingRecordToSettings(const IPhonePairingSettingsRecord &record, String &error); // Replace the complete pairing record through the same card transaction.
bool iphonePairingRecordMatchesUsbUdid(const char *udid, size_t udidBytes); // Require the current USB-captured phone identity before using saved pairing material.
void serviceInitialSettingsMigration(); // Move the live installation into the card settings file after network startup.
void serviceUnifiedEthernetSave();
void serviceUnifiedWifiSave();
bool settingsNetworkSavePending(); // Keep new network changes from overlapping a pending settings save.
bool settingsPrivateEditPending(); // Keep ordinary saves from replacing a private file edit during its network trials.
bool saveChargerSelectionToCard(const ChargerSelection &selection, String &error); // Write a detached proposal before any more permissive control request.
bool saveUnifiedSettingsFromCurrentTask(String &error); // Release the HTTP state lock while a complete card settings save runs.
bool saveUnifiedControlSetting(uint8_t setting, int value, String &error); // Apply and save a control selection through the card settings file.
bool persistOperatingMode(OperatingMode mode, String &error);
void applyOperatingModeSelection(OperatingMode mode);
void initializeControlModesFor(ControllerConfiguration &configuration); // Apply the existing startup Auto policy to an isolated or live configuration.
void initializeControlModes(); // Initialize the live controller modes through the shared startup policy.
bool persistGeneratorAutomatic(bool enabled, String &error);
bool persistInverterRemoteAutomatic(bool enabled, String &error);
bool prepareInverterRemoteConfigurationChange(const ControllerConfiguration &next, String &error);
void resetInverterRemoteRuntimeAfterConfigurationApplied(const ControllerConfiguration &previousConfiguration);
static String jsonEscape(String value);
static String floatJson(float value,uint8_t decimals); // Keep unsupported inverter values null on the dashboard.
String configurationStorageJson(); // Read persisted registry metadata without exposing credentials.
String settingsStorageHealthJson(); // Report card settings and recovery state without taking the storage lock.
bool settingsHasUnifiedGeneration(); // Identify a verified settings generation already applied to the running controller.
uint32_t settingsActiveGeneration(); // Read the exact settings generation applied under the control boundary.
bool activateUnifiedSettingsGeneration(uint32_t generation); // Publish activation only after the coordinator applies the same verified generation under the control boundary.
void prepareManagementIdentity(); // Initialize the device key once before radio and ADC use.
void beginBoardAndNetwork(); // Bring up the board interfaces and selected networks.
void prepareSettingsStorage(); // Mount the existing settings filesystems before configuration is loaded.
int loadCardSettingsAtBoot(String &error); // Select and apply the card settings before starting controls and transports.
void sealSettingsStorageBootstrap(); // Prevent first-use initialization after the configuration phase begins.
bool remountMicroSdAfterMaintenance(); // Remount through the commissioned SDMMC pins after a FatFs maintenance operation.
void loadCardMaintenanceState(); // Load the persistent storage-maintenance gate before mounting the removable card.
bool cardMaintenanceBlocksLegacyFormat(); // Disable the old mount-failure formatter during an explicit maintenance session.
bool cardMaintenanceBlocksWrites(); // Keep log mutations paused across reboot until restore is explicitly finished.
void serviceBoardAndNetwork(); // Advance link recovery without stopping the control loop.
void beginOtaUpdates(); // Configure password-free local OTA without waiting for Wi-Fi.
void serviceOtaTransport(); // Run the SDK receiver on the HTTP task so packet waits never occupy the control loop.
void serviceOtaUpdates(); // Keep OTA available whenever the commissioned Wi-Fi path is online.
bool serviceBrowserFirmwareUpdate(); // Yield command-line OTA while a bounded browser upload owns the updater.
bool requestWifiConfigurationApply(); // Save for station mode or schedule a reconnect after the settings response.
bool saveStationCredentials(const char *ssid,const char *password,String &error); // Save station credentials independently of unrelated device settings.
int readWifiProfileBank(unsigned bank,void *buffer,size_t size); // Read one private card record, distinguishing absent records from busy storage.
int wifiJournalPresence(); // Inspect private profile and bank presence without returning credentials.
bool inspectWifiJournalForMigration(void *first, void *second, size_t size, int &firstStatus, int &secondStatus, int &presence); // Capture both private banks under one storage lock.
bool writeWifiProfileBank(unsigned bank,const void *buffer,size_t size); // Write and compare one inactive card record under the storage lock.
bool wifiConfigurationChangePending(); // Exclude firmware replacement while a trial network may disconnect.
bool stageWifiConfigurationChange(const ControllerConfiguration &previous); // Journal the previous profile before persisting a trial network.
void beginRtc(); // Start the PCF85063 real-time clock.
void serviceRtc(); // Service RTC health without blocking transports.
bool rtcWriteEpoch(uint32_t epoch); // Persist synchronized time to the RTC.
const char *wifiStatusText(wl_status_t status); // Format a Wi-Fi station status for diagnostics.
void beginVictronBle(); // Start the shared Bluetooth scanner.
void serviceVictronBle(); // Dispatch fresh advertisements and retire stale measurements.
bool bleScannerActive(); // Report whether scanning is active.
bool smartSolar30ControlConnecting(); // Give a scheduled charger connection priority over a new monitoring session.
void observeRenogyAdvertisement(BLEAdvertisedDevice &device); // Pass discovery from the one shared scanner.
bool renogyConnectionPending(); // Pause scanning only until the radio opens the selected link.
bool renogyOpening(); // Keep two central connection attempts from starting together.
bool renogyNeedsLink(); // Share the available central slots with configured batteries.
void serviceRenogyInverters(); // Drain asynchronous notifications during the normal service pass.
bool renogyReadingFresh(const ModularDeviceRecord &record); // Require a matching model and fresh measurements.
String renogyInverterJson(bool diagnostics); // Report separate measured values and detailed link diagnostics.
String nearbyInvertersJson(); // Offer recent candidate addresses to the setup form only.
void appendRenogyMetrics(Print &out,const String &prefix,const ModularDeviceRecord &record); // Store readings against this inverter's stable ID.
uint32_t bleAdvertisementsSeen(); // Count advertisements for receiver diagnostics.
int32_t bleLastAdvertisementAgeSeconds(); // Seconds since a Bluetooth observation.
String victronReceptionJson(); // Separate pinned radio reception from accepted telemetry and rejected packets.
bool configureEthernetAddress(const String &address); // Persist a commissioned direct-network /24 address without changing Wi-Fi.
bool ethernetConfigurationChangePending();
bool stageEthernetConfiguration(const String &encoded, String &error);
String ethernetSettingsJson();
const char *ethernetConfigurationState();
bool hotspotConfigurationChangePending();
bool stageHotspotConfiguration(bool enabled, const String &ssid, const String &password, int channel, bool restart, String &error);
bool wifiHotspotOnline();
bool wifiStationPaused();
const char *wifiStationIdleReason(); // Expose wired standby without losing the saved wireless profile.
void restoreWifiConfigurationAfterSaveFailure();
bool wifiHotspotForwarding();
bool wifiHotspotEnabled();
bool wifiHotspotPasswordSet();
const char *wifiHotspotName();
int wifiHotspotChannel();
const char *wifiHotspotConfigurationState();
String wifiHotspotRadioJson();
String wiredRouteJson();
String wiredProbeJson();
bool requestWiredInternetProbe(uint32_t targetBytes);
bool requestWifiInternetProbe(uint32_t targetBytes); // Measure the station internet path without changing routes.
bool requestWiredMediaProbe();
String triStarDiagnosticsJson(); // Explain disabled service, retry attempts, and the exact failed transport boundary.
struct JbdPackView { // Return measurements and command readiness from one registry entry.
  const BatteryState *sample=nullptr; // Lifetime belongs to the session and is used only inside the current state read.
  float heaterW=NAN,preheatC=NAN,lastVolts=NAN,lastSoc=NAN; // Prior values remain separate from fresh observations.
  uint32_t lastMs=0; // Age the previous sample without inventing a connected pack.
  bool canControl=false,holding=false; // Distinguish verified identity from overvoltage protection.
}; // This view does not transfer ownership of the Bluetooth client.
JbdPackView jbdPackView(const char *id); // Resolve one saved identity and its current or previous measurements.
bool requestRegisteredJbdSwitch(const String &id,const String &operation,const String &value,String &message); // Route a verified command to exactly one battery.
const BatteryState *jbdReadingFor(const char *id); // Resolve the exact paired pack for metering and device pages.
void beginJbdBms(); // Initialize the configured BMS connection.
void requestJbdConnectionRefresh(); // Apply an explicit configured battery identity change through the existing service loop.
void serviceJbdChargeGuard(); // Check the high battery limit without blocking other control work.
bool jbdOvervoltageHolding(); // Inhibit managed sources during BMS stop verification.
String jbdOvervoltageJson(); // Report trip and charge switch evidence separately.
void serviceJbdBms(); // Advance BMS queries and timed requests.
void serviceJbdHeaterDiagnostic();
bool queueJbdHeaterDiagnostic(const String &command);
void markJbdDiscoveryStarted(); // Timestamp discovery without changing the protocol.
String jbdConnectionDiagnosticsJson(); // Publish current connection timing evidence.
bool queueJbdConsoleTransaction(const String &command);
void serviceJbdConsole();
void serviceJbdTimedHeater();
float jbdPreheatTemperatureC(); // Expose the current automatic preheat input to the read-only dashboard model.
const char *automaticHeaterStopReason(); // Share the automatic decision with the control loop and the Bluetooth worker.
float batteryHeaterEstimatedPowerW();
String jbdConsoleDiagnosticsJson(bool includeTrace);
bool jbdConnectionPending(); // Give a discovered battery priority before the shared scanner restarts.
void handleJbdAdvertisement(class BLEAdvertisedDevice &device); // Match a discovered peer against the installed battery.
bool requestJbdFets(bool chargeEnabled, bool dischargeEnabled, String &error); // Verify FET changes against a later basic-information reply.
bool requestJbdHeater(bool enabled, float startC, float stopC, String &error); // Command the JBD heating function with temperature limits.
/* Victron instant-readout BLE is telemetry-only on this target. */
void beginInstalledChargers(); // Initialize transports for configured chargers.
bool additionalTriStarChargingEnabled(const char *id,bool &enabled);
struct AdditionalTriStarRuntime;
struct ProStar40RuntimeState;
struct ChargerCommandEvidence;
struct AdditionalSolarEnergyCounter;
struct AdditionalSolarEnergyCounterHeader;
String solarEnergyCountersByIdJson();
bool getChargerCommandEvidence(const char *id,bool &requestedOn,bool &confirmed,uint32_t &completedMs,String &message);
void serviceInstalledChargers(); // Advance the charger polling schedule.
String morningstarCommandTimingJson(bool triStar); // Keep each Ethernet charger family’s command and readback timing separate.
String morningstarEthernetPollDiagnosticsJson(); // Expose bounded detached charger-owner diagnostics to the existing health report.
void invalidateMorningstarRegistryEpoch(); // Retire detached charger responses when settings exchange the device registry.
enum class SolarCommandDispatch : uint8_t { Direct, Busy, Pending, Complete }; // Keep an incomplete physical transaction distinct from a refused or confirmed command.
static SolarCommandDispatch queueAutomaticSmartSolar(const ModularDeviceRecord &record,bool enabled,String &readback,bool &confirmed); // Return before the Bluetooth worker sends or waits for the mode response.
static void recordChargerCommand(const ModularDeviceRecord &record,const char *id,bool enabled,bool confirmed,const String &readback); // Publish a matching physical transaction on the shared command history.
static bool solarAutomaticResultDue = false; // Reevaluate policy on the control loop after a Bluetooth completion.
struct SolarControllerCommand; // Make the solar policy record visible to Arduino prototype generation.
static void logSolarCommandResult(SolarControllerCommand &command,bool enabled,bool confirmed,const String &readback); // Keep automatic event handling in the solar policy module.
static void finishSolarAutomaticCommand(const char *id,bool enabled,bool confirmed,const String &readback); // Merge only a result still owned by the current solar request.
bool setInstalledChargerChargeEnabled(const char *id, bool enabled, String &readback); // Dispatch a charging request through the installed driver.
void beginProStar40(); // Initialize the UMC-1 ProStar40 path.
void serviceProStar40(); // Service the UMC-1 ProStar40 path.
bool setProStar40ChargeEnabled(bool enabled, String &readback); // Change ProStar40 charge disconnect with readback.
bool setProStar40ChargeEnabledFor(const char *controllerId, bool enabled, String &readback); // Route each registered UMC-1 by its stable identity.
bool proStarOutputStopped(const char *id); // Distinguish measured stop from disconnect-coil readback.
bool proStarChargeEnabled(const char *controllerId, bool &enabled, ChargeStage *sampledStage = nullptr, int *disconnectCoil = nullptr); // Return charging mode, stage and latch from the same fresh readback.
bool setSunSaverMpptChargeEnabledFor(const char *controllerId, bool enabled, String &readback); // Start or stop SunSaver MPPT only through its verified charge-disconnect coil.
bool sunSaverMpptChargeEnabled(const char *controllerId, bool &enabled); // Publish only fresh SunSaver charge-disconnect coil readback.
void resetMorningstarUsbDeviceState(const char *controllerId); // Invalidate polling and readback evidence after an identity or unit edit.
bool morningstarUsbLinkAvailableFor(const char *controllerId); // Check the exact enabled Morningstar UMC-1 identity.
bool morningstarUsbModbusTransferFor(const char *controllerId, const uint8_t *request, size_t requestLength, uint8_t *response, size_t responseCapacity, size_t &responseLength, String &error, bool allowSafetyStopDuringPause = false); // Serialize one RTU exchange through the shared USB-host transport.
String usbHostStatusJson(); // Expose host lifecycle over the primary wireless diagnostics.
bool requestUsbHostRetry(); // Release only a prior-boot startup hold through an explicit diagnostic.
bool requestUsbHostCycle(); // Queue one idle root-port recovery operation through the USB owner.
void beginSmartSolar30Control(); // Prepare the verified private Bluetooth command lane.
void serviceSmartSolar30Control(); // Publish bounded worker results under the shared state owner.
bool smartSolar30ControlReady(); // Require a fresh exact-identity command session.
bool smartSolar30ChargingEnabled(bool &enabled); // Read measured mode separately from requested state.
bool setSmartSolar30ChargeEnabledBle(bool enabled, String &readback); // Verify a newer mode GET after the bounded write.
bool smartSolarControlReadyFor(const char *id); // Resolve private-session readiness by stable configured charger identity.
bool smartSolarChargingEnabledFor(const char *id, bool &enabled); // Read one configured SmartSolar mode without borrowing another session.
bool setSmartSolarChargeEnabledBleFor(const char *id, bool enabled, String &readback); // Route a bounded private command to the selected configured charger.
String smartSolar30ControlDiagnosticsJson(); // Expose command and session evidence over Wi-Fi.
bool smartSolar30UsbControlReady(); // Preserve availability of the existing USB lane.
bool smartSolarUsbControlReadyFor(const char *id); // Resolve VE.Direct readiness by stable configured charger identity.
void beginUsbHost(); // Register the one generic USB host callback router without starting host mode.
void serviceUsbHost(); // Service the generic USB host lifecycle when host mode is enabled.
void serviceVictronUsbProtocol(); // Service SmartSolar30 VE.Direct freshness without owning the host.
void serviceUsbCallbacks(); // Drain the generic USB callback queue during bounded protocol waits.
bool usbHostReady(); // Report generic host-stack readiness without exposing the driver to protocol modules.
bool usbPortOnline(uint8_t slot); // Report one currently claimed generic USB slot.
bool usbPortSend(uint8_t slot, const uint8_t *data, size_t length); // Submit one bounded transfer through the generic host owner.
bool usbPortSnapshot(uint8_t slot, String &product, String &serial, bool &attached); // Read one neutral descriptor snapshot.
uint32_t victronUsbAttached(uint8_t slot, const char *productText, const char *serialText); // Classify one Victron descriptor.
void victronUsbData(uint8_t slot, const uint8_t *data, size_t length); // Route one Victron payload.
void victronUsbDetached(uint8_t slot, const char *productText, const char *serialText); // Release one Victron descriptor.
uint32_t morningstarUsbAttached(uint8_t slot, const char *productText, const char *serialText); // Classify one Morningstar descriptor.
void morningstarUsbData(uint8_t slot, const uint8_t *data, size_t length); // Route one Morningstar payload.
void morningstarUsbDetached(uint8_t slot, const char *productText, const char *serialText); // Release one Morningstar descriptor.
void beginVictronMk3Usb(); // Start read-only MK3 USB inquiry support.
void serviceVictronMk3Usb(); // Service read-only MK3 USB telemetry.
void beginRs485Transport(); // Initialize the Waveshare RS485 UART in receive-idle mode.
void serviceRs485Transport(); // Drain RS485 bytes without blocking the control loop.
void beginPowerBalance(); // Initialize derived power measurements.
void servicePowerBalance(); // Reconcile simultaneous power readings.
float measuredNetSolarPowerW(); // Return signed fresh solar output less measured camper loads.
float systemLoadPowerW(); // Return the measured whole-bus load boundary used for accounting.
void loadEnergyCounters(); // Restore cumulative energy counters without restoring stale live telemetry.
bool resetSolarPeriod(); // Start a new measured solar period on explicit request.
String solarPeriodBaseJson(); // Read the stored baseline for the History page.
uint16_t recoverEarlierDailyEnergy(const String &body); // Merge authenticated pre-boot measurements once into the current reporting day.
bool checkpointEnergyBeforeRestart(); // Keep control passes running while the existing storage worker commits its final records.
bool captureLifetimeEnergy(String &encoded); // Copy the current lifetime counters and period into validated JSON.
bool writeCapturedLifetimeEnergy(const String &encoded); // Write only immutable bytes while the existing storage owner is held.
void finishPeriodicEnergyLocked(); // Drain and publish any prior minute save before a synchronous writer, under state and storage ownership.
static bool serviceQueuedLogs(bool drain); // Transfer captured Trends and ordered events only after releasing controller state.
void servicePeriodicEnergyStorage(); // Run pending card transfers without taking the control state mutex.
// A parsed web settings/command request has priority over speculative storage work.
static std::atomic<bool> webSettingsWritePending{false};
bool settingsStoragePriority(); // Also covers USB marker and other shared settings transactions.
bool saveEnergyCounters(); // Persist cumulative energy counters at the logging cadence.
static bool sampleLocalDigitalInputs(); // Use the same debounce samples at a warm start and during normal control.
bool beginLocalIo(bool softwareRestart); // Return true only when the already connected Line Power path passed readback.
void serviceLocalIo(); // Service physical inputs and automatic relay decisions.
bool backupConfigurationBeforeCompactMigration(String &error); // Settings migration calls the card backup before the logging tab is compiled.
bool rs485SelectFraming(uint32_t config); // Request the configured meter framing through the transport owner.
bool rs485TransportReady(); // Require an initialized bus before polling a meter.
size_t rs485AvailableBytes(); // Query the receive buffer without changing transport state.
uint32_t rs485LastByteMs(); // Bound frame assembly using the last observed byte.
bool rs485ReadFrame(uint8_t *frame, size_t capacity, size_t &length); // Read within the supplied receive buffer.
bool rs485WriteFrame(const uint8_t *frame, size_t length); // Submit one meter request to the serial owner.
void mk3UsbTransportAttached(const char *product, const char *serial); // Forward USB identity to the read-only inverter decoder.
void mk3UsbReceiveBytes(const uint8_t *data, size_t length); // Forward incoming USB frames after attachment.
void mk3UsbTransportDetached(); // Invalidate readings when the USB transport disappears.
void beginAtsController(); // Start the selected transfer design with its outputs released.
void applyAtsWiringChange(); // Keep an unresolved transfer fault across a live wiring correction.
void serviceAtsController(); // Evaluate live contact feedback or the configured legacy assist.
const char *atsSourceText(AtsSource source); // Return the stable ATS source label.
const char *atsPhaseText(AtsPhase phase); // Return the stable ATS phase label.
bool acChargerBatteryPermitted(); // Shared permission for automated, manual and final AC relay pickup.
bool acChargerSourcePermitted();
bool lineChargerRatingPermitted(); // Check DC output independently of AC input.
bool acChargerCapacityPermitted(); // Last check before enabling the installed AC charger.
void loadLineOverload(); // Recover a latched overload before considering restart retention.
bool storeLineOverload(bool active); // Save a fault independently of any in-flight settings edit.
void refreshChargePolicy(const ControllerConfiguration &previous); // Reevaluate changed limits without waiting for the regular scheduler.
void recordLineChargeTransitions(); // Record charger and heater state changes even without a browser.
String lineChargeStatusJson(); // One compact controller decision for the four affected pages. // Fresh B must be supplying the camper before normal AC charging is permitted.
String atsStatusJson(); // Serialize ATS command, auxiliary, and fault evidence.
String acPowerFlowJson(); // Serialize current AC source, transfer, charger-branch and load evidence.
PzemAcMeterState *configuredPzemAcMeter(const char *id); // Resolve one configured PZEM measurement state by registry identity.
EnvironmentSensorState *configuredEnvironmentSensor(const char *id); // Resolve a serial climate instrument by its registry identity.
const ModularDeviceRecord *climateDevice(const char *role); // Cabinet air and camper air have independent owners.
const EnvironmentSensorState *freshClimateSensor(const ModularDeviceRecord *device); // Share one identity and freshness check across control and display.
PzemAcMeterState *linePowerMeter(); // Resolve the selected combined-current monitor or the single enabled AC unit.
const PzemAcMeterState *freshConfiguredPzemAcMeter(); // Resolve the configured AC-flow meter only when its response is fresh.
String pzemAcMetersJson();
String pzemDcMetersJson(); // Publish PZEM readings without exposing private configuration.
String environmentSensorsJson(); // Publish configured climate sensor identity and freshness without creating heat demand.
bool cabinHeatOutputAvailable(); // Check the current assignment without assuming any particular relay number.
String thermostatStatusJson(); // Publish optional thermostat status without actuating the unassigned furnace output.
void beginPzemAc(); // Initialize the registry-selected PZEM-016 poller without sending a command.
void servicePzemAc(); // Poll configured PZEM-016 devices cooperatively over RS485.
void forgetPzemAcMeter(const char *id); // Remove runtime measurement state when a device leaves the registry.
void forgetEnvironmentSensor(const char *id); // Remove runtime climate state when a sensor leaves the registry.
bool writeContactorPair(AtsSource selected); // Replace both coil requests in one verified expander transaction.
bool isAtsOutputChannel(uint8_t channel); // Identify the transient B-to-A Transfer Assist output.
void beginRgbStatus(); // Initialize the onboard WS2812 status pixel on GPIO38.
void serviceRgbStatus(); // Publish the selected status color at a bounded cadence.
bool writeBoardOutput(uint8_t channel, bool enabled, bool activeHigh); // Set one protected TCA9554 output channel.
bool registeredDeviceIoCompatible(const ControllerConfiguration &configuration, const ModularDeviceRecord *candidate = nullptr);
bool localDeviceChannels(const ModularDeviceRecord &record, uint8_t &input, uint8_t &output);
bool localDeviceInputActiveLow(const ModularDeviceRecord &record);
bool localDeviceOutputActiveHigh(const ModularDeviceRecord &record);
String localDevicesJson();
bool validIoAssignmentChannels(const ControllerConfiguration &configuration); // Zero means None; each nonzero channel has one owner.
bool validBalanceChargeSettings(uint32_t startMv, uint32_t clearMv, uint32_t delaySeconds); // Preserve the existing balancing threshold and delay validation.
void resetLocalIoInputEvidence(); // Invalidate role samples after configuration changes without writing any output.
bool readBoardOutput(uint8_t channel, bool &level); // Read one TCA9554 output-latch channel.
bool sampleRelayOutputs(); // Refresh actual pins and register levels independently before confirming a manual command.
bool applyManualCharger(uint8_t channel,bool on,bool activeHigh,bool line,ControlResult &result); // Use the ordinary current budget and final driver on a manual operation.
bool boardOutputLogicalEnabled(uint8_t channel, bool activeHigh, bool &known); // Resolve a logical relay enable from latch evidence.
bool boardOutputExpanderOnline(); // Report whether the onboard output expander responded.
bool boardOutputActiveHigh(uint8_t channel); // Report the configured polarity for each Controls relay row.
bool batteryChargeProtectionLatched(); // Include transient low-temperature holds in charger restart checks.
int8_t boardOutputMode(uint8_t channel); // Report each board output's current manual-on, manual-off, or automatic owner.
bool setBoardOutputMode(uint8_t channel, int8_t mode, String &message); // Select a bounded manual relay override or return it to automatic control.
void beginSolarAutomation(); // Initialize automatic charging demand.
void serviceSolarAutomation(); // Apply protection and per-device permissions before dispatch.
void beginControlEngine(); // Initialize operating policy from saved selections.
void serviceControlEngine(); // Apply protection before normal charging requests.
void serviceCamperDcLoadsPolicy(); // Apply mode and critical-battery policy to the Camper DC Loads master.
void beginGeneratorManager(); // Initialize generator command and sequencing.
void serviceGeneratorManager(); // Service generator command, feedback, and timing.
void serviceInverterRemotePolicy();
String inverterRemoteStatusJson();
const char *generatorPhaseText(GeneratorPhase phase); // Return a stable generator phase string.
bool requestGeneratorStart(const char *reason, bool manual); // Request generator operation.
bool requestGeneratorStop(const char *reason); // Request generator stop/cooldown.
const char *naturalSourceName(size_t index); // Return the stable name of a natural transition source.
const char *operatingModeText(OperatingMode mode); // Return a stable operating mode string.
const char *qualityText(MeasurementQuality quality); // Return a stable measurement provenance string.
ControlResult submitControlCommand(const String &body); // Validate and dispatch an operator request once.
bool batteryChargeProtectionLatchActive(); // Expose the actual protection latch independently of automatic recovery.
bool batteryChargeProtectionResetReady(String &reason); // Share battery reset eligibility with Controls.
bool acknowledgeSafetyLatch(String &reason); // Acknowledge a resolved battery latch without issuing a charger command.
bool generatorFaultResetReady(String &reason); // Share stopped generator reset eligibility without I2C polling.
bool resetGeneratorFault(String &reason); // Recheck the inactive output before clearing the generator fault.
struct DailyAccumulator; // Declare the daily record before Arduino emits cross-tab prototypes.
struct TrendSelection; // Declare the grouped History record before Arduino generates helper prototypes.
struct TrendHistoryJob; // Declare the queued History record before Arduino generates cross-tab helper prototypes.
struct TrendHistoryPath; // Declare the retained-segment path before Arduino generates index helper prototypes.
struct TrendArchiveRange;
struct TrendCompressedRun; struct TrendFastHistoryWriter; // Make the grouped writer types visible to Arduino-generated function prototypes.
struct TrendIdentityFrameView; struct TrendIdentityRequest; struct TrendIdentityDirectory; struct TrendIdentityDirectoryView; // Declare compressed History types before generated sketch prototypes.
struct TrendIdentitySourceReaderState; class TrendIdentityBlockAccumulator; struct TrendFastHistorySeal; struct TrendFastHistoryReady; struct TrendFastHistoryTail; struct TrendFastSession; // Declare background History and session types before generated sketch prototypes.
using TrendIdentityAccumulatorFlush = bool (*)(const char *, const char *, const uint8_t *, size_t, bool); // Declare the bounded History frame callback before generated sketch prototypes.
struct TrendHistoryIndexEntry; // Declare one validated byte/epoch block before Arduino generates index helper prototypes.
enum class TrendHistoryIndexStatus : uint8_t; // Declare index validation status before Arduino generates helper prototypes.
struct SunSaverMPPTRuntimeState; // Declare per-device charger state before Arduino generates cross-tab helper prototypes.
enum class CardMaintenanceState : uint8_t; // Declare persistent card-maintenance state before Arduino generates helper prototypes.
struct CardRestoreRecord; // Declare restore progress records before Arduino generates helper prototypes.
String currentDailyJson(); // Expose common-day energy and coverage through Wi-Fi diagnostics.
void beginLogging(); // Restore logging state and daily energy after card mount.
bool readOnboardRadioRecord(uint8_t *bytes, size_t length);
void beginHotspotPreferences();
bool readChargerPresetBackup(uint8_t slot, void *data, size_t size, uint32_t &hash);
bool writeChargerPresetBackup(uint8_t slot, const void *data, size_t size, uint32_t &hash);
void prepareEventLogMemory();
void prepareJbdConsoleMemory();
String eventLogMemoryJson();
struct ControlServiceSample { // Describe a single completed control pass using only permanently stored service names.
  const char *service = "Awaiting first pass"; // Give the first observation a distinct readable state.
  uint32_t serviceUs = 0, holdUs = 0, uptimeMs = 0; // Keep the winning interval, its enclosing hold and its completion time together.
};
struct ControlPassTiming { // The control owner measures consecutive stages with wrap-safe unsigned subtraction.
  uint32_t previousUs; // Start the first interval at state-lock acquisition.
  ControlServiceSample sample; // Keep all intermediate measurements local to this pass.
  explicit ControlPassTiming(uint32_t startedUs) : previousUs(startedUs) {} // Avoid any heap allocation in the control loop.
  void finish(const char *name, uint32_t nowUs = micros()) { // Close the interval immediately after a service returns.
    const uint32_t elapsedUs = nowUs - previousUs; // Unsigned subtraction also handles micros rollover.
    if (elapsedUs > sample.serviceUs) { sample.service = name; sample.serviceUs = elapsedUs; } // Retain the dominant interval from this same pass.
    previousUs = nowUs; // The next interval starts where this one ended.
  }
};
static portMUX_TYPE controlTimingMux = portMUX_INITIALIZER_UNLOCKED; // Protect paired samples when Health reads them on the other core.
static ControlServiceSample slowestControlPass, latestSlowControlPass; // Retain the boot maximum and the most recent hold of at least 250 ms.
static uint32_t slowControlPassCount = 0; // Count qualifying passes since this boot.
void serviceLogging(ControlPassTiming &timing); // Time the accumulator, telemetry write and durable checkpoints individually.
String cardMaintenanceJson(); // Report bounded card-maintenance state and restore progress.
uint16_t cardMaintenanceCommand(const String &operation, String &response); // Pause, delete the named unrelated file, queue formatting, restore, or finish.
uint16_t beginCardRestoreFile(const String &name, uint64_t expectedBytes, String &response); // Create or resume one allow-listed backup file without truncation.
uint16_t restoreCardFileChunk(const String &name, uint64_t offset, const uint8_t *bytes, size_t length, String &response); // Append or verify one bounded idempotent restore chunk.
void recoverMountedLogArchiveSequence(); // Reconcile retained archive IDs after a removable card mounts late.
void logEvent(const char *severity, const char *source, const String &message); // Record this event so it can be inspected later.
String eventsJson(); // Serialize the recent event window.
String recordedChargeHoldsJson(uint32_t from); // Read historical policy intervals independently of the recent alarms list.
String retainedEventsJson(uint16_t limit, const String &path, uint32_t beforeOffset, uint32_t expectedGeneration); // Page actual retained events without loading the full archive.
String storageRetentionJson(); // Expose implemented logging limits and free-space policy.
String solarPolicyJson(); // Explain the current mode request and measured water-heating gates.
struct BatteryBankReading; // The automatic charger policy shares the bank snapshot defined with the configured instruments.
String chargeCurrentLimitJson();
bool chargePreheatRequested(); // Let the existing timed heater serve a fresh charge demand without overriding its safety checks.
bool adaptiveChargerAllowed(uint8_t channel); // Check the staged budget for a local charger output before any start.
bool solarManualStartAllowed(); // Check the current charging policy and fresh battery conditions before a manual start.
bool batteryChargeVoltageBlocked();
const char *chargeVoltageWaitReason(); // Share the measured reason without changing permission.
String solarOutputJson(); // Report delivered solar current by device.
String chargeVoltageStatusJson();
bool morningstarProfileIdentity(const ModularDeviceRecord &record, String &error);
bool readMorningstarProfile(const ModularDeviceRecord &record, float values[2], float &scale, String &error);
bool writeMorningstarProfile(const ModularDeviceRecord &record, uint8_t field, float value, float scale, String &error);
bool readSmartSolarProfile(const char *id, float values[2], bool &userDefined);
bool smartSolarProfileRange(const char *id, uint16_t &minimumCv, uint16_t &maximumCv);
String smartSolarPresetStatus(const char *id);
String smartSolarPresetReadings(const char *id);
bool requestSmartSolarEditablePreset(const char *id, unsigned expectedPreset, String &error);
bool smartSolarPresetPending(const char *id);
bool startSmartSolarProfileWrite(const char *id, uint8_t field, uint16_t cv, uint32_t &sequence);
int smartSolarProfileWriteResult(const char *id, uint32_t sequence);
void serviceChargerVoltageEdit();

uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch,
                               const String &deviceId, String &responseBody);
uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch,
                               const String &deviceId, String &responseBody, bool compact); // Allow the dashboard to request bounded compact History rows.
uint16_t createTrendHistoryJob(const String &metrics, uint32_t fromEpoch, uint32_t toEpoch,
                               const String &deviceId, String &responseBody, bool compact, bool packed); // Bind the optional packed response before queue publication.
uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch,
                                   String &responseBody, bool compact, bool preserveDeviceDensity); // Queue exact pairs with optional per-device sampling density.
uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch,
                                   String &responseBody, bool compact, bool preserveDeviceDensity, bool packed); // Bind packed output to the same grouped job.
uint16_t createTrendHistoryPairJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch,
                                   String &responseBody, bool compact); // Preserve the original grouped History entry point.
bool parseHistoryTrendJobId(const String &text, uint32_t &id);
uint16_t pollTrendHistoryJob(uint32_t id, String &responseBody, const String *&completedArray);
uint16_t releaseTrendHistoryJob(uint32_t id);
uint32_t historyPlotCadence() { return controllerConfig.loggingIntervalSeconds; } // Snapshot the configured recording interval while the request owns state.
void captureHistorySliceInputs(); // Snapshot the read policy with both locks held before releasing control state.
void serviceHistoryJobs(); // Only the storage owner may advance the scanner.
static void finishHistoryClearLocked(); // Commit the new reporting day while holding state and recorder ownership.
bool historyJobsPending(); // Read the queue only under storage ownership.
bool historyFastPreparationPending(); // Keep bounded background preparation moving between cooperative worker yields.
void serviceBatteryWeekStorage(); // Preload the chart using the card mutex outside the control lock.
void serviceHistoryStoragePreparation(); // Complete an index reserve check on the existing worker only after releasing controller state.
void beginWebServer(); // Register dashboard and management routes.
void serviceWebServer(); // Service pending HTTP operations.
void printSerialStatus(); // Print a measured live snapshot for the recovery serial monitor.
String readOnlySelfTestJson(); // Shared bounded inspection, without issuing actuator commands.
String rgbStatusJson(); // Expose the commanded onboard pixel state without claiming optical feedback.
bool handleSerialCommand(const String &command); // Route explicit serial actions through existing control boundaries.
// Shared Modbus TCP helpers used by the independent installed charger paths. All addresses are
// zero-based PDU addresses; device modules own scaling, safety, and readback.
bool parseProStarEthernetEndpoint(const char *endpoint, IPAddress &host, uint16_t &port);
bool modbusReadProductCode(const char *host, uint16_t port, uint8_t unit, String &productCode, String &error);
bool modbusReadHolding(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Read Modbus holding registers from the configured peer.
                        uint16_t count, uint16_t *output, String &error); // Return complete register values or a diagnostic reason.
bool modbusReadCoils(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Read consecutive coil states.
                    uint16_t count, bool *output, String &error); // A missing response must never be interpreted as Off.
bool modbusReadDiscreteInputs(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Read discrete input bits independently of coils.
                             uint16_t count, bool *output, String &error); // Decode a complete response into the supplied destination.
bool modbusWriteRegister(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Write one register at the supplied unit address.
                         uint16_t value, String &error); // The caller verifies the resulting setting.
String proStarControlDiagnosticsJson(); // Expose exact ProStar FC05/FC01 evidence through Health only.
bool modbusWriteCoilObserved(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Capture the exact FC05 echo for health diagnostics.
                             bool value, uint16_t &echoAddress, uint16_t &echoValue, String &error); // Keep command behavior identical while exposing observed echo fields.
bool modbusWriteCoil(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Write one binary coil through the configured transport.
                     bool value, String &error); // Verify the equipment state separately from the write reply.


// Wiring changes start in the PinMap map above: named channels, polarity,
// collision checks, and automatic migration of changed sketch defaults.

/* One shared instance exists for each electrical or infrastructure authority.
 * Subsystem files update these objects cooperatively; the recursive mutex is
 * available where a multi-field snapshot must remain internally consistent. */
SolsticeWebServer webServer(80); // Keep the existing port 80 service while exposing its measured listener state.
Preferences preferences;
ControllerConfiguration controllerConfig;
BatteryState batteryState;
DcLoadMeterState dcLoadMeterState;
InverterLoadMeterState inverterLoadMeterState;
LinePowerControl linePowerControl; // This state outlives any one charger or source request.
std::deque<PzemAcMeterState> pzemAcMeters; // Keep each configured PZEM-016 runtime state by stable ID.
std::deque<EnvironmentSensorState> environmentSensors; // Keep each climate sensor runtime state by stable registry identity.
PowerBalanceState powerBalanceState;
std::array<NaturalSourceObservation, 3> naturalSourceObservations{};
LocalIoState localIoState;
AtsState atsState;
InverterRemoteState inverterRemoteState;
SolarAutomationState solarAutomationState;
GeneratorState generatorState;
EnergyCounters energyCounters;
std::deque<ControllerState> controllers;
size_t controllerCount = 0;
SemaphoreHandle_t stateMutex = nullptr;
SemaphoreHandle_t historyStorageMutex = nullptr; // Protect the open History handle during short filesystem operations.
bool wifiOnline = false;
bool ethernetOnline = false;
WifiDiagnostics wifiDiagnostics;
OtaDiagnostics otaDiagnostics; // Keep the Wi-Fi update path visible through the shared diagnostics API.
RadioSignal anyBluetoothSignal; // Measure nearby Bluetooth traffic without claiming a device identity.
RadioSignal jbdBluetoothSignal; // Measure the pinned JBD advertisement independently from GATT connection state.
std::array<RadioSignal, SMARTSOLAR30_COUNT> smartSolarBluetoothSignals{}; // Measure each configured SmartSolar advertisement.
std::array<RadioSignal, SMARTSHUNT_COUNT> smartShuntBluetoothSignals{}; // Measure each configured SmartShunt advertisement.
bool flashLoggingOnline = false;
bool clockSynchronized = false;
uint32_t epochAtSync = 0;
int64_t monotonicAtSyncUs = 0; // The 64-bit Espressif timer continues past a 49-day millis rollover.
const char *controllerClockSource = "Unavailable"; // Source of the currently applied UTC anchor.
bool networkTimeSeen = false; // A valid retained clock alone does not establish network synchronization.
portMUX_TYPE clockAnchorMux = portMUX_INITIALIZER_UNLOCKED; // Keep cross-core clock reads and anchor replacement coherent.
bool sdCardOnline = false; // Keep removable-card mount validity separate from LittleFS fallback.
bool settingsStartupRecoveryHold = false; // Keep controls stopped if the saved settings cannot be loaded safely.
static TaskHandle_t historyWorkerHandle = nullptr; // Keep the optional History worker available for diagnostics and fallback.
static constexpr uint32_t HISTORY_WORKER_STACK_BYTES = 16384; // Give History and its ROM compressor a larger measured internal stack.
static std::atomic<uint32_t> historyStateLockWaitUs{0}; // Retain the latest History worker state-lock wait without blocking readers.
static std::atomic<uint32_t> historyMaximumStateLockWaitUs{0}; // Retain the maximum observed History worker state-lock wait.
static std::atomic<uint32_t> historyStateLockAcquisitions{0}; // Count successful History worker state-lock acquisitions.
static std::atomic<uint32_t> historyStateLockTimeouts{0}; // Count bounded History worker state-lock acquisition timeouts.
static std::atomic<uint32_t> historyActiveLockTimeouts{0}; // Count lock timeouts while the worker knows a History job remains pending.
static std::atomic<uint32_t> historyActiveMaximumLockWaitUs{0}; // Retain the largest lock wait while History work is pending.
static std::atomic<uint32_t> historyLongestDetachedUs{0}, historyConcurrentPasses{0}; // Measure controller progress through the longest detached reader pass.
static std::atomic<uint32_t> controlMaximumWaitUs{0}; // Separate controller lock contention from the service duration inside the lock.
static std::atomic<uint32_t> completedControlPasses{0}; // Count finished control iterations independently of HTTP and storage.
static std::atomic<uint32_t> controlLockHoldUs{0}; // Retain the latest cooperative control-loop state-lock hold duration.
static std::atomic<uint32_t> controlMaximumLockHoldUs{0}; // Retain the maximum cooperative control-loop state-lock hold duration.
static std::atomic<uint32_t> chargerServiceUs{0}; // Retain the latest installed-charger service duration.
static std::atomic<uint32_t> chargerMaximumServiceUs{0}; // Retain the maximum installed-charger service duration.
static void recordTimingMaximum(std::atomic<uint32_t> &target, uint32_t sample) { // Update a bounded timing maximum without taking a mutex.
  uint32_t observed = target.load(std::memory_order_relaxed); // Read the current maximum before attempting the lock-free update.
  while (sample > observed && !target.compare_exchange_weak(observed, sample, std::memory_order_relaxed, std::memory_order_relaxed)) { /* Retry only when another writer changed the maximum. */ } // Preserve the larger sample under concurrent updates.
}
bool historyWorkerActive() { return historyWorkerHandle != nullptr; } // Distinguish the worker from the existing control-loop fallback.
uint32_t historyWorkerStackFree() { return historyWorkerHandle ? uxTaskGetStackHighWaterMark(historyWorkerHandle) : 0; } // Report measured stack margin only when the worker exists.
static void historyWorkerTask(void *) { // Advance bounded History work independently of the slower control-loop cadence.
  bool workPending = false; // Retain the last lock-protected queue observation through brief state contention.
  for (;;) { // Keep the worker ready for later requests without recreating its stack.
    uint32_t waitMs = workPending ? 2 : 100; // Retry an active job promptly while keeping the idle backoff.
    if (!settingsStoragePriority()) { // Leave captured log/energy records queued during a checked settings transaction.
      serviceQueuedLogs(false); // Drain complete immutable log records on the existing storage worker.
      if (!settingsStoragePriority()) servicePeriodicEnergyStorage(); // Give the next settings phase priority over another card write.
    }
    const uint32_t lockWaitStartedUs = micros(); // Start the bounded measurement before attempting the shared state lock.
    const bool lockAcquired = stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(50)) == pdTRUE; // Serialize History with the same state owner used by the control loop.
    const uint32_t lockWaitUs = micros() - lockWaitStartedUs; // Measure the actual worker wait, including a timeout interval.
    if (stateMutex) { historyStateLockWaitUs.store(lockWaitUs, std::memory_order_relaxed); recordTimingMaximum(historyMaximumStateLockWaitUs, lockWaitUs); } // Publish this attempt without taking another lock.
    if (stateMutex && workPending) { recordTimingMaximum(historyActiveMaximumLockWaitUs, lockWaitUs); if (!lockAcquired) historyActiveLockTimeouts.fetch_add(1U, std::memory_order_relaxed); } // Separate contention during an active job from the ordinary idle worker.
    if (lockAcquired) { historyStateLockAcquisitions.fetch_add(1U, std::memory_order_relaxed); // Count only successful worker state-lock acquisitions.
      const bool prepareStorage = !settingsStartupRecoveryHold && !settingsStoragePriority(); // Capture the recovery gate before releasing shared state.
      const bool storage = prepareStorage && historyStorageMutex && xSemaphoreTakeRecursive(historyStorageMutex, 0) == pdTRUE; // Never hold up controls for a busy card.
    if (storage) { finishHistoryClearLocked(); captureHistorySliceInputs(); } // Publish any completed reset before scheduling the next slice.
      xSemaphoreGiveRecursive(stateMutex); // No card scan, index preparation or chart serialization may retain the controller lock.
      if (storage) { // Retain the same card identity and queue lease through this slice.
        const uint32_t passesBefore = completedControlPasses.load(std::memory_order_relaxed), started = micros(); // Compare controller progress with the actual scan duration.
        serviceHistoryJobs(); // Recursive storage acquisition protects the same scanner on the single-task path.
        workPending = historyJobsPending() || historyFastPreparationPending(); // Read pending flags before freeing the queue.
        const uint32_t elapsed = micros() - started; // Count even a long uninterruptible card operation.
        if (elapsed > historyLongestDetachedUs.load(std::memory_order_relaxed)) { // Only this worker publishes the slowest slice.
          historyConcurrentPasses.store(completedControlPasses.load(std::memory_order_relaxed) - passesBefore, std::memory_order_relaxed); // Count control passes completed during this exact slice.
          historyLongestDetachedUs.store(elapsed, std::memory_order_release); // Publish elapsed time after its control count.
        } // No telemetry writes on ordinary faster slices.
        xSemaphoreGiveRecursive(historyStorageMutex); // Never reacquire controller state while owning storage.
      } else if (!prepareStorage) workPending = false; // Preserve a queued job's short retry when the card is busy.
      waitMs = workPending ? 2 : 100; // Yield to logging and interactive requests between reads.
      if (prepareStorage) serviceBatteryWeekStorage(); // A slow card seek cannot hold off a control pass.
      if (prepareStorage) serviceHistoryStoragePreparation(); // Query allocation and start optional index files with controls unlocked and without reversing mutex order.
    } else if (stateMutex) { historyStateLockTimeouts.fetch_add(1U, std::memory_order_relaxed); } // Count a bounded contention timeout without touching History or peripherals.
    vTaskDelay(pdMS_TO_TICKS(waitMs) ? pdMS_TO_TICKS(waitMs) : 1); // Yield at least one scheduler tick between bounded passes.
  } // Continue until the controller restarts.
}
uint64_t sdCardBytes = 0; // Keep removable-card capacity available to the API.
bool rtcOnline = false; // Keep PCF85063 transport validity available to the API.
bool rtcTimeValid = false; // Keep RTC time validity separate from network synchronization.

void setup() {
  Serial.begin(115200); // Open the recovery serial port at 115200 bits per second.
  delay(250); // Yield briefly so other tasks and the radio can run.
  Serial.printf("\nSolstice controller %s starting\n", SOLSTICE_VERSION);
  beginSerialDiagnostics(printSerialStatus, handleSerialCommand); // Start the nonblocking command/status channel before peripheral discovery.
  prepareEventLogMemory(); // Allocate the event records before startup callbacks can log.
  prepareJbdConsoleMemory(); // Allocate the diagnostic trace before either Bluetooth task can use it.

  stateMutex = xSemaphoreCreateRecursiveMutex(); // Coordinate shared state access between the controller's running tasks.
  if (stateMutex == nullptr) {
    Serial.println("Fatal: state mutex allocation failed");
    while (true) delay(1000); // Continue only while this condition holds.
  }
  historyStorageMutex = xSemaphoreCreateRecursiveMutex(); // Serialize callback file writes and nested rotation with the retained History handle.
  if (historyStorageMutex == nullptr) { // Do not enable filesystem mutation without the handle-ownership guard.
    Serial.println("Fatal: History storage mutex allocation failed");
    while (true) delay(1000); // Continue only while this condition holds.
  }

  /* Inventory and infrastructure begin before discovery clients. Logging is
   * brought up before device transports so their first connection/failure
   * events are retained. No initializer waits indefinitely for hardware. */
  markCommissioningAction("startup-configuration"); // Retain the last attempted startup stage for wireless recovery.
  loadCardMaintenanceState(); // Read maintenance state before mounting the card or writing any settings.
  prepareSettingsStorage(); // Make the SD settings file available before loading configuration.
  prepareManagementIdentity(); // Enroll only during the pre-radio, single-owner card bootstrap.
  String settingsStartupError; const int settingsStartup = loadCardSettingsAtBoot(settingsStartupError); // Load the card file, or identify a genuinely unmigrated installation.
  sealSettingsStorageBootstrap(); // Close the early-storage gate before configuration and controls can start.
  if (settingsStartup < 0) { // Keep control outputs and device transports uninitialized when saved settings are uncertain.
    settingsStartupRecoveryHold = true; Serial.println(settingsStartupError); // Make the reason visible on the recovery console.
    beginBoardAndNetwork(); beginOtaUpdates(); beginHotspotPreferences(); beginWebServer(); // Keep available network and firmware recovery paths running without starting controls.
    return; // Do not initialize actuators from a stale or incomplete configuration.
  }
  if (settingsStartup == 0) { loadConfiguration(); initializeControlModes(); } // Load legacy settings only before the first card migration.
  markCommissioningAction("startup-network"); // Retain the last attempted startup stage for wireless recovery.
  beginBoardAndNetwork(); // Start Wi-Fi and local network discovery.
  markCommissioningAction("startup-ota"); // Retain the last attempted startup stage for wireless recovery.
  beginOtaUpdates(); // Prepare the local update service; listening begins when Wi-Fi is online.
  markCommissioningAction("startup-local-io"); // Retain the last attempted startup stage for wireless recovery.
  loadLineOverload(); // Never retain a supply that was deliberately disconnected for excess current.
  const bool lineRetained = beginLocalIo(!linePowerControl.tripped && settingsStartup == 1 && esp_reset_reason() == ESP_RST_SW); // Only a software reset with verified card settings can inherit an existing supply.
  markCommissioningAction("startup-ats"); // Retain the last attempted ATS stage for wireless recovery.
  if (!lineRetained) beginAtsController(); // Keep the normal released start for a cold boot, saved Off, unknown position or changed supply.
  beginRgbStatus(); // Initialize the onboard status pixel now that the fixed board map is active.
  markCommissioningAction("startup-clock"); // Retain the last attempted startup stage for wireless recovery.
  beginRtc(); // Start the PCF85063 and restore a retained clock when available.
  markCommissioningAction("startup-logging"); // Retain the last attempted startup stage for wireless recovery.
  beginLogging(); // Open the onboard logs.
  beginHotspotPreferences(); // Load the saved Wi-Fi settings and any earlier channel record before starting the radio.
  markCommissioningAction("startup-control"); // Retain the last attempted startup stage for wireless recovery.
  beginControlEngine(); // Initialize device state and charging safety.
  markCommissioningAction("startup-generator"); // Retain the last attempted startup stage for wireless recovery.
  beginGeneratorManager(); // Initialize RO7 generator command sequencing before any automatic request.
  markCommissioningAction("startup-solar-policy"); // Retain the last attempted startup stage for wireless recovery.
  beginSolarAutomation();
  markCommissioningAction("startup-bluetooth"); // Retain the last attempted startup stage for wireless recovery.
  beginVictronBle(); // Prepare encrypted Victron Bluetooth readings.
  markCommissioningAction("startup-smartsolar-control"); // Retain the last attempted startup stage for wireless recovery.
  beginSmartSolar30Control(); // Initialize the dedicated command worker without blocking the control loop.
  markCommissioningAction("startup-usb-config"); // Retain the last attempted startup stage for wireless recovery.
  beginUsbHost(); // Register the generic USB host boundary without starting host mode.
  markCommissioningAction("startup-mk3-config"); // Retain the last attempted startup stage for wireless recovery.
  beginVictronMk3Usb(); // Prepare the read-only MK3 USB path.
  markCommissioningAction("startup-rs485"); // Retain the last attempted startup stage for wireless recovery.
  beginRs485Transport(); // Prepare the board RS485 bus without sending a command.
  beginPzemAc(); // Prepare the registry-selected PZEM-016 reader without claiming a connected meter.
  markCommissioningAction("startup-battery"); // Retain the last attempted startup stage for wireless recovery.
  beginJbdBms(); // Prepare battery communications.
  markCommissioningAction("startup-chargers"); // Retain the last attempted startup stage for wireless recovery.
  beginInstalledChargers(); // Prepare installed charger polling.
  markCommissioningAction("startup-accounting"); // Retain the last attempted startup stage for wireless recovery.
  beginPowerBalance();
  markCommissioningAction("startup-web"); // Retain the last attempted startup stage for wireless recovery.
  beginWebServer(); // Register the web pages and API handlers.
  if (xTaskCreatePinnedToCoreWithCaps(historyWorkerTask, "history", HISTORY_WORKER_STACK_BYTES, nullptr, 1, &historyWorkerHandle, 0, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) { historyWorkerHandle = nullptr; logEvent("warning", "history", "History worker unavailable; using the control loop"); } // Require an internal stack and retain the existing service path if allocation fails.
  markCommissioningAction("startup-complete");
  logEvent("info", "system", String("Solstice firmware ") + SOLSTICE_VERSION + " started"); // Record this event so it can be inspected later.
}

void loop() {
  if (settingsStartupRecoveryHold) { if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); serviceBoardAndNetwork(); serviceOtaUpdates(); if (stateMutex) xSemaphoreGiveRecursive(stateMutex); serviceWebServer(); delay(2); return; } // Preserve network and update recovery without servicing physical controls.
  /* Every service routine is required to return quickly. Fixed cadence and
   * reconnect backoff live inside each subsystem, so a missing BLE device,
   * Wi-Fi peer or onboard-log fault cannot starve the rest of the controller. */
  const uint32_t beforeControlLockUs = micros(); // Start before requesting the shared state lock.
  if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); // Serialize cooperative state updates with the dedicated HTTP task.
  const uint32_t controlLockStartedUs = micros(); // Start measuring after the cooperative control-loop state lock is acquired.
  recordTimingMaximum(controlMaximumWaitUs,controlLockStartedUs-beforeControlLockUs); // Retain the worst measured lock wait, including startup.
  ControlPassTiming timing(controlLockStartedUs); // Attribute each interval while this pass owns control state.
  serviceSerialDiagnostics(); timing.finish("Serial diagnostics"); // Drain owner diagnostics before transport work without blocking the loop.
  serviceBoardAndNetwork(); timing.finish("Board and network"); // Keep Wi-Fi connected and the clock current.
  serviceOtaUpdates(); timing.finish("Firmware update"); // Service local OTA before USB host mode removes recovery serial access.
  serviceRtc(); timing.finish("Clock"); // Keep PCF85063 health current without blocking transports.
  serviceJbdBms(); timing.finish("Battery Bluetooth"); // Consume a pending battery connection before starting another discovery window.
  serviceJbdChargeGuard(); // A charge-only stop gets priority over additional diagnostic and heater transactions.
  serviceJbdConsole(); timing.finish("Battery console"); // Serialize explicit raw transactions on the existing battery transport.
  serviceJbdTimedHeater(); timing.finish("Battery heater"); // Refresh only a live, safe heating request through the existing BLE owner.
  serviceJbdHeaterDiagnostic(); timing.finish("Heater diagnostic"); // Bounded, explicitly requested tests; no automatic heater policy.
  serviceRenogyInverters(); timing.finish("Inverter Bluetooth"); // Yield radio setup to battery protection and established charger control.
  serviceVictronBle(); timing.finish("Victron Bluetooth"); // Maintain Victron Bluetooth discovery after the pending connection gets its turn.
  serviceSmartSolar30Control(); timing.finish("SmartSolar control"); // Drain private Bluetooth observations under the shared state mutex.
  serviceUsbHost(); timing.finish("USB host"); // Run the delayed generic USB owner after its wireless recovery and SD-marker gates.
  serviceVictronUsbProtocol(); timing.finish("Victron USB"); // Maintain VE.Direct protocol freshness without owning generic USB startup.
  for (ControllerState &solar : controllers) if (solar.kind == ChargerKind::SMARTSOLAR30) // Publish this charger instance’s verified control session.
    solar.controlOnline = smartSolarControlReadyFor(solar.id) || smartSolarUsbControlReadyFor(solar.id); // Never borrow another configured charger's authenticated session.
  timing.finish("Charger control status"); // Include time spent projecting each configured charger’s control readiness.
  serviceVictronMk3Usb(); timing.finish("Inverter USB"); // Maintain read-only MK3 telemetry.
  serviceRs485Transport(); timing.finish("RS485"); // Drain RS485 receive bytes cooperatively.
  servicePzemAc(); timing.finish("Power meter"); // Poll the configured PZEM-016 AC meter without blocking the control loop.
  const uint32_t chargerServiceStartedUs = micros(); // Start measuring synchronous installed-charger service work.
  serviceInstalledChargers(); timing.finish("Solar charger polling"); // Poll connected installed charger chargers.
  const uint32_t measuredChargerServiceUs = micros() - chargerServiceStartedUs; // Capture the complete installed-charger service duration.
  chargerServiceUs.store(measuredChargerServiceUs, std::memory_order_relaxed); // Publish the latest charger duration without blocking control.
  recordTimingMaximum(chargerMaximumServiceUs, measuredChargerServiceUs); // Retain the largest charger duration for delayed-service correlation.
  serviceRelayOverrides(millis()); // Relinquish expired requests before any output controller runs.
  serviceLocalIo(); timing.finish("Board inputs and outputs"); // Read charging contacts and manage the fan.
  serviceAtsController(); timing.finish("Transfer switch"); // Check transfer feedback before evaluating inverter demand.
  serviceInverterRemotePolicy(); timing.finish("Inverter control"); // Apply only an explicitly configured inverter remote policy.
  serviceRgbStatus(); timing.finish("Status light"); // Keep the onboard status pixel aligned with measured controller state.
  serviceGeneratorManager(); timing.finish("Generator control"); // Maintain generator command and actual-running state.
  serviceSolarAutomation(); timing.finish("Solar control"); // Apply state-of-charge direct-charger and surplus-heating policy.
  servicePowerBalance(); timing.finish("Power balance"); // Calculate an unmetered source only when the measurements allow it.
  serviceCamperDcLoadsPolicy(); timing.finish("Camper loads"); // Keep Camper DC Loads on in Active, off in Storage, and shed only at critical battery state.
  serviceControlEngine(); timing.finish("Battery protection"); // Enforce battery protection and control freshness.
  recordLineChargeTransitions(); // Capture the final charger and heater decisions for this pass.
  serviceChargerVoltageEdit(); timing.finish("Charge voltage settings"); // Account for pending charger configuration.
  serviceLogging(timing); timing.finish("Logging schedule"); // Include the idle and early-return paths.
  if (!historyWorkerHandle && !settingsStoragePriority()) serviceHistoryJobs(); // Preserve the original serialized fallback if the History worker did not start.
  if (stateMutex) { // Commit a coherent sample before releasing shared control state.
    const uint32_t endUs = micros(); // Use one end timestamp for the last service and the complete hold.
    timing.finish("History service", endUs); // Include the optional fallback only when this core performed it.
    const uint32_t holdUs = endUs - controlLockStartedUs; // Measure only the time for which this pass owned state.
    controlLockHoldUs.store(holdUs, std::memory_order_relaxed); // Preserve the existing latest duration.
    const bool newMaximum = holdUs > controlMaximumLockHoldUs.load(std::memory_order_relaxed); // Only the control loop publishes this maximum.
    if (newMaximum || holdUs >= 250000U) { // Avoid cross-core critical sections on ordinary fast passes.
      timing.sample.holdUs = holdUs; timing.sample.uptimeMs = millis(); // Identify the specific observed pass.
      portENTER_CRITICAL(&controlTimingMux); // Publish plain-data records atomically for diagnostic readers.
      if (newMaximum) slowestControlPass = timing.sample; // Retain the service from the longest overall pass.
      if (holdUs >= 250000U) { latestSlowControlPass = timing.sample; ++slowControlPassCount; } // Keep recurring slow passes visible after the boot maximum.
      portEXIT_CRITICAL(&controlTimingMux);
      if (newMaximum) controlMaximumLockHoldUs.store(holdUs, std::memory_order_relaxed); // Publish the matching legacy maximum.
    }
    xSemaphoreGiveRecursive(stateMutex); // Release ownership before HTTP or the scheduler runs.
  }
  completedControlPasses.fetch_add(1U, std::memory_order_relaxed); // Count only a completed control pass with its state lock released.
  if (!historyWorkerHandle && !settingsStoragePriority()) { serviceQueuedLogs(false); if (!settingsStoragePriority()) servicePeriodicEnergyStorage(); } // Use the same writer after unlocking when the optional worker is unavailable.
  serviceWebServer(); // Answer browser requests after slow control services release the shared state lock.
  delay(2); // Yield briefly so other tasks and the radio can run.
}

void printSerialStatus() { // Print measured state without turning a missing device into a false zero.
  const uint32_t now = millis();
  Serial.printf("STATUS version=%s board=Waveshare ESP32-S3-POE-ETH-8DI-8RO uptime_ms=%lu wifi=%s ethernet=%s mdns=%s hostname=%s.local rtc=%s microSD=%s usb_host=%s\n",
                SOLSTICE_VERSION, static_cast<unsigned long>(now),
                wifiOnline ? "online" : "offline", ethernetOnline ? "online" : "offline",
                mdnsResponderOnline() ? "online" : "offline", SOLSTICE_HOSTNAME,
                rtcOnline ? (rtcTimeValid ? "valid" : "present-invalid-time") : "offline",
                sdCardOnline ? "mounted" : "unavailable", usbHostReady() ? "ready" : "not-ready");
  Serial.printf("BATTERY JBD connected=%s fresh=%s soc=%.2f current_a=%.2f voltage_v=%.2f power_w=%.2f cells=%u heater_state=%s heater_control=%s\n",
                batteryState.jbdConnected ? "yes" : "no", batteryState.jbdFresh() ? "yes" : "no",
                batteryState.jbdSocPct.valid ? batteryState.jbdSocPct.value : NAN,
                batteryState.jbdCurrentA.valid ? batteryState.jbdCurrentA.value : NAN,
                batteryState.jbdVoltageV.valid ? batteryState.jbdVoltageV.value : NAN,
                batteryState.jbdPowerW.valid ? batteryState.jbdPowerW.value : NAN,
                static_cast<unsigned>(batteryState.cellCount),
                batteryState.heaterStateKnown ? (batteryState.heaterOn ? "on" : "off") : "unknown",
                batteryState.heaterControlVerified ? "verified" : controllerConfig.batteryHeaterControlEnabled ? "enabled-unverified" : "disabled");
  Serial.printf("BLUETOOTH advertisements=%lu last_age_s=%ld scanner=%s\n",
                static_cast<unsigned long>(bleAdvertisementsSeen()),
                static_cast<long>(bleLastAdvertisementAgeSeconds()),
                bleScannerActive() ? "active" : "idle");
  Serial.printf("SMARTSHUNT role=Camper_DC_Loads configured=%s address=%s key=%s fresh=%s voltage_v=%.2f current_a=%.2f power_w=%.2f\n",
                controllerConfig.smartShuntMac[0] ? "yes" : "no",
                controllerConfig.smartShuntMac[0] ? controllerConfig.smartShuntMac : "unavailable",
                controllerConfig.smartShuntKeyHex[0] ? "set" : "missing",
                dcLoadMeterState.fresh() ? "yes" : "no",
                dcLoadMeterState.voltageSenseV.valid ? dcLoadMeterState.voltageSenseV.value : NAN,
                dcLoadMeterState.currentA.valid ? dcLoadMeterState.currentA.value : NAN,
                dcLoadMeterState.fresh() ? dcLoadMeterState.powerW() : NAN);
  Serial.printf("SMARTSHUNT role=Inverter configured=%s enabled=%s address=%s key=%s fresh=%s voltage_v=%.2f current_a=%.2f power_w=%.2f\n",
                controllerConfig.inverterShuntMac[0] ? "yes" : "no",
                controllerConfig.inverterShuntEnabled ? "yes" : "no",
                controllerConfig.inverterShuntMac[0] ? controllerConfig.inverterShuntMac : "unavailable",
                controllerConfig.inverterShuntKeyHex[0] ? "set" : "missing",
                inverterLoadMeterState.fresh() ? "yes" : "no",
                inverterLoadMeterState.voltageSenseV.valid ? inverterLoadMeterState.voltageSenseV.value : NAN,
                inverterLoadMeterState.currentA.valid ? inverterLoadMeterState.currentA.value : NAN,
                inverterLoadMeterState.fresh() ? inverterLoadMeterState.powerW() : NAN);
  for (size_t index = 0; index < controllerCount; ++index) {
    const ControllerState &controller = controllers[index];
    const bool fresh = controller.lastSeenMs && static_cast<uint32_t>(now - controller.lastSeenMs) <= CONTROLLER_STALE_MS;
    Serial.printf("DEVICE id=%s health=%s fresh=%s control=%s transport=%s pv_w=%.2f charge_w=%.2f\n",
                  controller.id, healthText(controller.health), fresh ? "yes" : "no",
                  controller.controlOnline ? "online" : "offline",
                  modularDeviceTelemetrySource(controller.id).c_str(),
                  controller.pvPowerW.valid ? controller.pvPowerW.value : NAN,
                  controller.chargePowerW.valid ? controller.chargePowerW.value : NAN);
  }
  Serial.printf("OUTPUTS expander=%s fan=%s generator_command=%s generator_feedback=%s\n",
                boardOutputExpanderOnline() ? "online" : "offline",
                localIoState.fanCommandOn ? "on" : "off",
                generatorState.commandOn ? "on" : "off",
                localIoState.generatorRunningKnown ? (localIoState.generatorRunning ? "running" : "stopped") : "unknown");
  Serial.printf("POLICY action=%s reason=%s quality=%s\n", solarAutomationState.action,
                solarAutomationState.reason, qualityText(powerBalanceState.quality));
}

bool handleSerialCommand(const String &rawCommand) { // Keep serial controls narrow and reuse the tested API command boundary.
  String command = rawCommand;
  command.trim();
  if (command.equalsIgnoreCase("selftest")) { Serial.println(readOnlySelfTestJson()); return true; }
  if (command.equalsIgnoreCase("usb host retry")) return requestUsbHostRetry();
  if (command.equalsIgnoreCase("usb host cycle")) return requestUsbHostCycle(); // Admit one asynchronous root-port cycle through the generic USB owner.
  if (command.equalsIgnoreCase("network probe")) return requestWiredInternetProbe(64 * 1024);
  if (command.equalsIgnoreCase("network probe 256k")) return requestWiredInternetProbe(256 * 1024);
  if (command.equalsIgnoreCase("network probe 1m")) return requestWiredInternetProbe(1024 * 1024);
  if (command.equalsIgnoreCase("network probe wifi")) return requestWifiInternetProbe(64 * 1024); // Run the existing bounded sample through Wi-Fi.
  if (command.equalsIgnoreCase("network probe wifi 256k")) return requestWifiInternetProbe(256 * 1024); // Permit a longer station throughput sample.
  if (command.equalsIgnoreCase("network probe wifi 1m")) return requestWifiInternetProbe(1024 * 1024); // Permit the largest existing bounded station sample.
  if (command.equalsIgnoreCase("network probe media")) return requestWiredMediaProbe();
  if (command.startsWith("ethernet address ")) {
    return configureEthernetAddress(command.substring(17));
  }
  if (command.equalsIgnoreCase("status")) {
    printSerialStatus();
    return true;
  }
  if (command.equalsIgnoreCase("devices") || command.equalsIgnoreCase("transport")) {
    printSerialStatus();
    return true;
  }
  if (command.equalsIgnoreCase("outputs")) {
    Serial.printf("OUTPUTS expander=%s fan=%s generator_command=%s generator_feedback=%s\n", // Show the actual output without a second fan mode.
                  boardOutputExpanderOnline() ? "online" : "offline",
                  localIoState.fanCommandOn ? "on" : "off", // The fan follows the dedicated cabinet sensor.
                  generatorState.commandOn ? "on" : "off",
                  localIoState.generatorRunningKnown ? (localIoState.generatorRunning ? "running" : "stopped") : "unknown");
    return true;
  }
  if (command.equalsIgnoreCase("version")) {
    Serial.printf("VERSION %s board=Waveshare ESP32-S3-POE-ETH-8DI-8RO\n", SOLSTICE_VERSION);
    return true;
  }
  if (command.startsWith("rgb ")) {
    String message;
    const bool accepted = setRgbDiagnosticOverride(command.substring(4), message);
    Serial.printf("RGB accepted=%s message=%s\n", accepted ? "yes" : "no", message.c_str());
    return accepted;
  }
  if (command.startsWith("output ")) {
    const String remainder = command.substring(7);
    const int separator = remainder.indexOf(' ');
    if (separator != 1 || remainder[0] < '1' || remainder[0] > '8') return false;
    String mode = remainder.substring(separator + 1);
    mode.trim(); mode.toLowerCase();
    if (mode != "on" && mode != "off" && mode != "auto") return false;
    const String body = String("{\"request_id\":\"diagnostic-") + millis() +
                        String("\",\"target\":\"relay\",\"operation\":\"mode\",\"channel\":") + remainder[0] +
                        String(",\"value\":\"") + mode + "\"}";
    const ControlResult result = submitControlCommand(body);
    Serial.printf("OUTPUT channel=%c mode=%s accepted=%s acknowledged=%s readback=%s message=%s\n",
                  remainder[0], mode.c_str(), result.accepted ? "yes" : "no",
                  result.acknowledged ? "yes" : "no", result.readbackMatched ? "yes" : "no", result.message.c_str());
    return result.accepted;
  }
  if (command.startsWith("generator ")) {
    const String operation = command.substring(10);
    if (operation != "start" && operation != "stop") return false;
    const String body = String("{\"request_id\":\"serial-") + millis() +
                        String("\",\"target\":\"generator\",\"operation\":\"") + operation + "\",\"value\":\"\"}";
    const ControlResult result = submitControlCommand(body);
    Serial.printf("CONTROL target=generator accepted=%s acknowledged=%s readback=%s message=%s\n",
                  result.accepted ? "yes" : "no", result.acknowledged ? "yes" : "no",
                  result.readbackMatched ? "yes" : "no", result.message.c_str());
    return true;
  }
  if (command.startsWith("charger ")) {
    const String remainder = command.substring(8);
    const int separator = remainder.indexOf(' ');
    if (separator <= 0) return false;
    const String target = remainder.substring(0, separator);
    const String operation = remainder.substring(separator + 1);
    const ModularDeviceRecord *registered=findModularDevice(target.c_str());
    if (!registered || !registered->enabled || !findController(target.c_str()) ||
        (operation != "start" && operation != "stop")) return false; // The common safe router owns every configured charger instance.
    const bool enable = operation == "start";
    const String body = String("{\"request_id\":\"serial-") + millis() +
                        String("\",\"target\":\"") + target +
                        String("\",\"operation\":\"enable\",\"value\":") + (enable ? "true" : "false") + "}";
    const ControlResult result = submitControlCommand(body);
    Serial.printf("CONTROL target=%s requested=%s accepted=%s acknowledged=%s readback=%s message=%s\n",
                  target.c_str(), operation.c_str(), result.accepted ? "yes" : "no",
                  result.acknowledged ? "yes" : "no", result.readbackMatched ? "yes" : "no",
                  result.message.c_str());
    return true;
  }
  if (command.startsWith("jbd tx ")) return queueJbdConsoleTransaction(command);
  if (command.startsWith("jbd heater ")) return queueJbdHeaterDiagnostic(command);
  if (command.startsWith("jbd ") || command.indexOf("heater") >= 0 || command.indexOf("fet") >= 0 || command.indexOf("reset") >= 0) {
    Serial.println("ERR JBD heater/FET/reset commands require current identity, telemetry, acknowledgement, and matching readback; no BMS command was sent");
    return true;
  }
  return false;
}
