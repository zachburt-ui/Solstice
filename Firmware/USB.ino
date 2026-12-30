/*
 * Generic USB host ownership.
 *
 * This file is the only firmware module that starts the FTDI USB host,
 * registers the transport callbacks, stores neutral descriptor snapshots, and
 * applies the recovery gate. Protocol modules classify their own devices and
 * receive only their own payloads through the neutral boundary below.
 */
#include "FTDI_USB_Host.h" // Keep the low-level host implementation private to this module.
#include <array> // Keep the neutral descriptor table bounded by host capacity.
#include <driver/gpio.h> // Release the native USB pads after Arduino's serial teardown.
#include <soc/io_mux_reg.h> // Use the target SDK's internal USB D- and D+ pin assignments.

enum class SettingsUsbHostMarkerSaveStatus : uint8_t; // Share the SD-backed marker worker status without taking ownership of its implementation.
bool usbHostStartupMarkerPending(); // Read the boot-applied USB recovery marker before host startup.
bool usbHostStartupMarkerPresent(); // Detect an older settings file before consulting the former read-only NVS hold.
bool submitUsbHostStartupMarkerSave(bool pending); // Queue one SD settings transaction for the requested marker value.
uint32_t usbHostMarkerWorkerStackFree(); // Report measured spare stack after the marker worker finishes.
uint8_t usbHostMarkerWorkerPhase(); // Report the bounded progress phase for the active marker save.
bool usbHostMarkerWorkerMemoryAvailable(); // Check the worker's actual stack requirement before automatic retries.
bool usbHostMarkerRecoveryBlocked(); // Check whether interrupted settings need recovery before attempting another marker write.
SettingsUsbHostMarkerSaveStatus pollUsbHostStartupMarkerSave(String *error); // Observe completion without blocking the USB owner task.

static_assert(USB_HOST_SLOT_COUNT == FTDI_USB_MAX_DEVICES, "USB host capacity changed without updating the neutral boundary");

static uint32_t usbHostAttached(uint8_t slot, const char *productText, const char *serialText); // Keep generic protocol attachment classification in USB.ino.

struct UsbPortRecord {
  bool attached = false;
  String product;
  String serial;
};

enum class UsbProtocolOwner : uint8_t { NONE, VICTRON, MORNINGSTAR }; // Keep generic protocol ownership separate from Apple protocol ownership.
static std::array<UsbPortRecord, USB_HOST_SLOT_COUNT> usbPorts{}; // Retain neutral descriptor snapshots for configured USB protocols.
static std::array<UsbProtocolOwner, USB_HOST_SLOT_COUNT> usbOwners{}; // Route generic USB callbacks to the claimed protocol owner.


static bool validUsbSlot(uint8_t slot) { return slot < usbPorts.size(); }


bool usbPortSnapshot(uint8_t slot, String &product, String &serial, bool &attached) {
  if (!validUsbSlot(slot)) { product = ""; serial = ""; attached = false; return false; }
  const UsbPortRecord &port = usbPorts[slot];
  product = port.product;
  serial = port.serial;
  attached = port.attached;
  return true;
}

bool usbPortOnline(uint8_t slot) {
  return validUsbSlot(slot) && usbPorts[slot].attached && ftdiUsbOnline(slot);
}

bool usbPortSend(uint8_t slot, const uint8_t *data, size_t length) {
  return usbPortOnline(slot) && ftdiUsbSend(slot, data, length);
}

void serviceUsbCallbacks() { // Drain generic host callbacks for configured FTDI devices.
  ftdiUsbServiceCallbacks(); // Keep generic host callback execution in USB.ino.
}

static uint32_t usbHostAttached(uint8_t slot, const char *productText, const char *serialText) { // Claim one generic USB slot only for a supported protocol owner.
  if (!validUsbSlot(slot) || !productText) return 0; // Reject malformed host enumeration facts.
  UsbPortRecord &port = usbPorts[slot]; // Retain the neutral descriptor snapshot for protocol consumers.
  port.product = productText; // Copy the measured product label without exposing host storage.
  port.serial = serialText ? serialText : ""; // Copy the measured serial label when present.
  port.attached = true; // Publish the candidate before protocol-specific classification.
  usbOwners[slot] = UsbProtocolOwner::NONE; // Reset any stale protocol ownership.
  const uint32_t victronBaud = victronUsbAttached(slot, productText, serialText); // Let Victron claim only its recognized cable.
  if (victronBaud) { usbOwners[slot] = UsbProtocolOwner::VICTRON; return victronBaud; } // Preserve the existing Victron owner and baud result.
  const uint32_t morningstarBaud = morningstarUsbAttached(slot, productText, serialText); // Let Morningstar claim only its recognized cable.
  if (morningstarBaud) { usbOwners[slot] = UsbProtocolOwner::MORNINGSTAR; return morningstarBaud; } // Preserve the existing Morningstar owner and baud result.
  port.attached = false; // Withdraw unsupported generic devices.
  port.product = ""; // Erase the rejected product snapshot.
  port.serial = ""; // Erase the rejected serial snapshot.
  return 0; // Report no generic protocol claim.
}

static void usbHostData(uint8_t slot, const uint8_t *data, size_t length) {
  if (!validUsbSlot(slot) || !usbPorts[slot].attached || !data || !length) return;
  switch (usbOwners[slot]) {
    case UsbProtocolOwner::VICTRON: victronUsbData(slot, data, length); break;
    case UsbProtocolOwner::MORNINGSTAR: morningstarUsbData(slot, data, length); break;
    default: break;
  }
}

static void usbHostDetached(uint8_t slot, const char *productText, const char *serialText) {
  if (!validUsbSlot(slot)) return;
  switch (usbOwners[slot]) {
    case UsbProtocolOwner::VICTRON: victronUsbDetached(slot, productText, serialText); break;
    case UsbProtocolOwner::MORNINGSTAR: morningstarUsbDetached(slot, productText, serialText); break;
    default: break;
  }
  usbOwners[slot] = UsbProtocolOwner::NONE;
  usbPorts[slot] = UsbPortRecord{};
}

static bool usbHostStartupAttempted = false;
static bool usbHostRecoveryHold = false;
static const char *usbHostRecoveryReason = "none"; // Distinguish a prior interrupted startup from a failed marker save in diagnostics.
static String usbHostMarkerLastFailure; // Retain the most recent bounded settings error for recovery diagnostics.
static bool usbNativeSerialReleased = false;
static bool usbHostGuardCleared = false;
static bool usbHostStartWarning = false;
static bool usbHostMarkerSavePending = false; // Track a queued marker transaction without issuing duplicate writes.
static bool usbHostMarkerSaveValue = false; // Retain the value associated with the queued transaction.
static bool usbHostMarkerPersisted = false; // Cache the last known durable marker value for lifecycle decisions.
static bool usbHostMarkerWaitingForMemory = false; // Report that the durable marker remains while the worker stack cannot fit.
static bool usbHostStartAuthorized = false; // Permit host start only after the pending marker is durably recorded.
static uint32_t usbHostStartedMs = 0;
static uint32_t usbHostReadySinceMs = 0;
static uint32_t usbHostMarkerRetryAtMs = 0; // Bound retries when the post-start settings worker cannot be created or saved.
static constexpr uint32_t USB_HOST_START_DELAY_MS = 30000;
static constexpr uint32_t USB_HOST_MARKER_RETRY_MS = 30000; // Leave network and enumeration memory available between failed marker attempts.
static constexpr bool USB_HOST_STARTUP_ENABLED = true; // Enable host startup only after the SD checkpoint and wireless recovery gates pass.

void beginUsbHost() {
  ftdiUsbSetCallbacks(usbHostAttached, usbHostData, usbHostDetached);
  usbHostMarkerPersisted = usbHostStartupMarkerPending(); // Use the SD settings snapshot loaded before this startup hook.
  if (!usbHostStartupMarkerPresent()) { Preferences legacy; if (legacy.begin("solstice-usb", true)) { usbHostMarkerPersisted = legacy.getBool("start_pending", false); legacy.end(); } } // Preserve an old interrupted-start hold only until the SD document gains its own marker.
  usbHostRecoveryHold = usbHostMarkerPersisted; // Preserve the interrupted-start recovery gate until an explicit retry is persisted.
  usbHostRecoveryReason = usbHostRecoveryHold ? "previous_start_interrupted" : "none"; // Retain the measured cause without claiming host initialization ran.
  if (usbHostRecoveryHold) logEvent("warning", "usb_host", "Previous host startup was interrupted; Wi-Fi recovery remains available");
  if (!USB_HOST_STARTUP_ENABLED) logEvent("info", "usb_host", "USB host startup is disabled for native USB recovery flashing");
}

bool requestUsbHostRetry() {
  if (!usbHostRecoveryHold || usbHostStartupAttempted || usbHostMarkerSavePending || usbHostStartAuthorized || usbHostMarkerRecoveryBlocked()) return false; // Never retry an interrupted settings transaction before storage recovery.
  usbHostMarkerSaveValue = false; // Clear the recovery marker only through the existing serialized SD transaction.
  if (!submitUsbHostStartupMarkerSave(usbHostMarkerSaveValue)) return false;
  usbHostMarkerSavePending = true; // Keep the hold until the worker reports durable success.
  markCommissioningAction("usb-host-retry-requested");
  logEvent("info", "usb_host", "Interrupted-start hold clearing requested"); // Report the queued request without claiming the SD write has completed.
  return true;
}

bool usbHostReady() {
  return ftdiUsbReady();
}

bool requestUsbHostCycle() { // Queue a root-port restart without bypassing generic USB host ownership.
  return ftdiUsbRequestRootPortPowerCycle(); // Report queue admission; diagnostics report the actual result.
}


String usbHostStatusJson() {
  return String("{\"enabled\":") + (USB_HOST_STARTUP_ENABLED ? "true" : "false") +
      ",\"native_serial_released\":" + (usbNativeSerialReleased ? "true" : "false") +
      ",\"startup_attempted\":" + (usbHostStartupAttempted ? "true" : "false") +
      ",\"recovery_hold\":" + (usbHostRecoveryHold ? "true" : "false") +
      ",\"recovery_reason\":\"" + usbHostRecoveryReason + "\"" + // Explain the host hold without exposing settings values.
      ",\"marker_save_pending\":" + (usbHostMarkerSavePending ? "true" : "false") + // Distinguish a queued save from a durable checkpoint.
      ",\"marker_waiting_for_memory\":" + (usbHostMarkerWaitingForMemory ? "true" : "false") + // Explain why the durable startup marker has not yet been cleared.
      ",\"marker_waiting_for_settings_recovery\":" + (usbHostMarkerRecoveryBlocked() ? "true" : "false") + // Distinguish interrupted settings publication from memory admission.
      ",\"marker_last_failure\":\"" + jsonEscape(usbHostMarkerLastFailure) + "\"" + // Keep a failed asynchronous save visible after its worker result is consumed.
      ",\"marker_worker_phase\":" + String(usbHostMarkerWorkerPhase()) + // Expose progress without claiming the checkpoint is durable.
      ",\"marker_worker_stack_free_bytes\":" + String(usbHostMarkerWorkerStackFree()) + // Expose actual completed worker stack headroom.
      ",\"startup_guard_cleared\":" + (usbHostGuardCleared ? "true" : "false") +
      ",\"start_delay_ms\":" + USB_HOST_START_DELAY_MS +
      ",\"driver\":" + ftdiUsbDiagnosticsJson() + "}";
}

void serviceUsbHost() {
  serviceUsbCallbacks(); // Drain protocol events while the main state owner holds the normal service boundary.
  String markerError; // Keep worker failure text local to this nonblocking polling pass.
  const SettingsUsbHostMarkerSaveStatus markerStatus = pollUsbHostStartupMarkerSave(&markerError); // Observe the shared settings worker without waiting under stateMutex.
  if (usbHostMarkerSavePending && markerStatus == SettingsUsbHostMarkerSaveStatus::SUCCESS) {
    usbHostMarkerSavePending = false; // Allow the next lifecycle operation only after the transaction completed.
    usbHostMarkerWaitingForMemory = false; // Clear the memory wait only after an accepted save completes.
    usbHostMarkerLastFailure = ""; // Clear the previous marker failure only after a confirmed successful save.
    usbHostMarkerPersisted = usbHostMarkerSaveValue; // Reflect the value now known to be in the SD settings document.
    usbHostGuardCleared = !usbHostMarkerPersisted; // Preserve the status meaning used by existing diagnostics.
    if (!usbHostMarkerPersisted) { usbHostRecoveryHold = false; usbHostRecoveryReason = "none"; } // Release an interrupted-start hold only after durable clearing.
    if (usbHostMarkerPersisted) usbHostStartAuthorized = true; // Permit the initial host start after durable checkpointing.
  } else if (markerStatus == SettingsUsbHostMarkerSaveStatus::FAILED) { // Report worker creation failures as well as accepted-job failures.
    usbHostMarkerSavePending = false; // Permit a later retry while retaining the previous durable value.
    usbHostMarkerLastFailure = markerError; // Preserve the specific worker failure after polling consumes its result.
    if (usbHostMarkerSaveValue) { usbHostRecoveryHold = true; usbHostRecoveryReason = "marker_save_failed"; } else if (usbHostRecoveryHold) usbHostRecoveryReason = "marker_clear_failed"; // Distinguish a failed checkpoint from a failed attempt to clear the old hold.
    logEvent("error", "usb_host", String("USB host recovery marker save failed: ") + markerError);
  }
  if (!USB_HOST_STARTUP_ENABLED) return; // Preserve the compile-time recovery gate when native USB must remain available.
  if (!usbHostStartupAttempted && usbHostStartAuthorized && wifiOnline && otaDiagnostics.serviceOnline && !otaDiagnostics.updateActive) { // Recheck the recovery path after the asynchronous settings transaction completes.
    usbHostStartupAttempted = true; // Mark the attempt only after its interrupted-start checkpoint is durable.
    usbHostStartAuthorized = false; // Consume the one-shot authorization for this startup attempt.
    usbHostStartedMs = millis(); // Start the readiness timeout at the actual host launch.
    markCommissioningAction("usb-host-start");
    logEvent("info", "usb_host", "Releasing native USB serial and starting USB host; OTA and Wi-Fi diagnostics remain active");
    Serial.end(); // Release the native USB serial interrupt and buffers before starting the host.
    usbNativeSerialReleased = true; // Record the serial shutdown separately from physical USB detection.
    const esp_err_t usbDmRelease = gpio_set_direction(static_cast<gpio_num_t>(USB_INT_PHY0_DM_GPIO_NUM), GPIO_MODE_DISABLE); // Stop the serial teardown from holding D- low before host initialization.
    const esp_err_t usbDpRelease = gpio_set_direction(static_cast<gpio_num_t>(USB_INT_PHY0_DP_GPIO_NUM), GPIO_MODE_DISABLE); // Stop the serial teardown from holding D+ low before host initialization.
    if (usbDmRelease != ESP_OK || usbDpRelease != ESP_OK) { markCommissioningAction("usb-host-pad-release-failed"); logEvent("error", "usb_host", "USB data pin release failed; host startup was held"); return; } // Retain wireless recovery if either commissioned USB pad could not be released.
    if (!ftdiUsbBegin()) {
      markCommissioningAction("usb-host-task-failed");
      logEvent("error", "usb_host", "USB host task could not start; wireless diagnostics remain available");
    }
  }
  if (!usbHostStartupAttempted && !usbHostRecoveryHold && !usbHostMarkerPersisted && !usbHostMarkerSavePending && millis() >= USB_HOST_START_DELAY_MS &&
      wifiOnline && otaDiagnostics.serviceOnline && !otaDiagnostics.updateActive) {
    usbHostMarkerSaveValue = true; // Persist the interrupted-start checkpoint before releasing native USB.
    if (!submitUsbHostStartupMarkerSave(usbHostMarkerSaveValue)) {
      usbHostRecoveryHold = true;
      usbHostRecoveryReason = "marker_queue_failed"; // Record that no durable checkpoint job was accepted.
      markCommissioningAction("usb-host-guard-write-failed");
      logEvent("error", "usb_host", "Host startup held because its recovery checkpoint could not be saved");
    } else {
      usbHostMarkerSavePending = true; // Wait for the worker result on a later service pass.
    }
  }
  if (usbHostStartupAttempted && ftdiUsbReady()) {
    if (!usbHostReadySinceMs) {
      usbHostReadySinceMs = millis();
      markCommissioningAction("usb-host-ready");
      logEvent("info", "usb_host", "USB host driver ready; peripheral protocol evidence remains separate");
    }
    if (!usbHostMarkerSavePending && usbHostMarkerPersisted && !usbHostMarkerRecoveryBlocked() && millis() - usbHostReadySinceMs >= 5000 && (!usbHostMarkerRetryAtMs || static_cast<int32_t>(millis() - usbHostMarkerRetryAtMs) >= 0)) {
      usbHostMarkerSaveValue = false; // Clear the checkpoint only after the host has remained ready for the existing grace period.
      usbHostMarkerRetryAtMs = millis() + USB_HOST_MARKER_RETRY_MS; // Bound both immediate allocation failures and later asynchronous save failures.
      usbHostMarkerWaitingForMemory = !usbHostMarkerWorkerMemoryAvailable(); // Keep the marker durable while no contiguous external worker stack can fit.
      if (!usbHostMarkerWaitingForMemory && submitUsbHostStartupMarkerSave(usbHostMarkerSaveValue)) usbHostMarkerSavePending = true; // Queue only when admission is possible; the worker still owns the definitive allocation result.
    }
  } else if (usbHostStartupAttempted && !usbHostStartWarning && millis() - usbHostStartedMs >= 10000) {
    usbHostStartWarning = true;
    logEvent("warning", "usb_host", "USB host has not reached ready state; inspect driver diagnostics");
  }
}
