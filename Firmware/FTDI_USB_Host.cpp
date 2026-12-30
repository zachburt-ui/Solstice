/*
 * Transport-neutral FTDI USB-host layer for the Waveshare ESP32-S3 board.
 *
 * This module owns USB enumeration, descriptor reads, FTDI control transfers,
 * bulk receive status-byte removal, hot-plug lifecycle, and bounded writes.
 * It retains only the commissioned FTDI transport and generic host lifecycle.
 * Protocol modules register callbacks and select the line baud from the
 * product descriptor; this file does not know about SmartSolar30, MK3, JBD,
 * charge profiles, voltage setpoints, or any controller policy.
 *
 * The host accepts only the commissioned FTDI VID/PID pair 0403:6015. A
 * matching workstation USB link is not evidence that a cable is attached to
 * the ESP32-S3 host connector; protocol modules must still validate frames.
 */
#include "FTDI_USB_Host.h" // Expose the transport-neutral FTDI boundary.
#include <array> // Keep the fixed hot-plug device table bounded.
#include <atomic> // Coordinate failed host-task cleanup across the two task owners.
#include <string.h> // Copy bounded queue messages independently of caller lifetime.
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/idf_additions.h> // Create and reclaim a PSRAM-stacked host task with the SDK's matching APIs.
#include <freertos/queue.h>
#include <esp_heap_caps.h> // Place task-only message payloads in external RAM, leaving internal RAM for USB DMA.
#if defined(CONFIG_IDF_TARGET_ESP32S3) // Restrict the controller register view to the commissioned ESP32-S3.
#include <soc/usb_dwc_struct.h> // Read the USB host root-port status without writing controller registers.
#include <soc/usb_wrap_struct.h> // Read the host PHY routing and pad-enable state.
#include <soc/rtc_cntl_struct.h> // Read the shared native USB PHY selector.
#include <soc/rtc_cntl_reg.h> // Decode the selector using this target's SDK-defined masks.
#include <soc/gpio_struct.h> // Observe the data-pad open-drain configuration without changing it.
#include <soc/io_mux_reg.h> // Identify the target's native USB data pins.
#endif // Preserve builds for other ESP targets without this register layout.
#if defined(CONFIG_IDF_TARGET_ESP32S3) // Decode only the commissioned target's RTC selector layout.
static constexpr uint32_t USB_PHY_MUX_SOFTWARE_MASK = RTC_CNTL_SW_HW_USB_PHY_SEL_M; // Use the SDK-defined software-control field.
static constexpr uint32_t USB_PHY_MUX_OTG_MASK = RTC_CNTL_SW_USB_PHY_SEL_M; // Use the SDK-defined OTG selector field.
#else // Other targets do not publish this ESP32-S3-specific sample.
static constexpr uint32_t USB_PHY_MUX_SOFTWARE_MASK = 0; // Keep unsupported targets buildable without inventing a sample.
static constexpr uint32_t USB_PHY_MUX_OTG_MASK = 0; // Keep unsupported targets buildable without inventing a sample.
#endif

#if __has_include(<usb/usb_host.h>) && __has_include(<usb/usb_types_ch9.h>)
#define SOLSTICE_FTDI_USB_HOST_AVAILABLE 1
#include <usb/usb_host.h> // Use the ESP-IDF USB host stack when the board core exposes it.
#include <usb/usb_types_ch9.h> // Decode standard USB descriptors and setup packets.
#else
#define SOLSTICE_FTDI_USB_HOST_AVAILABLE 0
#endif

#if SOLSTICE_FTDI_USB_HOST_AVAILABLE

struct FtdiUsbPort { // Keep USB ownership state separate from protocol state.
  uint32_t generation = 0; // Never apply a queued command to a reused cable slot.
  uint16_t vendorId = 0, productId = 0;
  bool closing = false, closeFlushed = false, interfaceClaimed = false;
  bool receivePending = false, controlPending = false, lineConfigured = false;
  bool awaitingClassification = false;
  uint16_t pendingWrites = 0;
  uint32_t classificationStartedMs = 0;
  bool allocated = false; // Keep the table slot assigned while the device is opening or online.
  bool online = false; // Publish online only after endpoints and callbacks are ready.
  uint8_t address = 0; // Preserve the USB device address supplied by the host stack.
  usb_device_handle_t device = nullptr; // Keep the claimed device handle for transfers.
  uint8_t interfaceNumber = 0; // Preserve the claimed FTDI interface number.
  uint8_t endpointIn = 0; // Preserve the bulk IN endpoint address.
  uint8_t endpointOut = 0; // Preserve the bulk OUT endpoint address.
  uint16_t endpointInMps = 64; // Preserve the bulk IN maximum packet size.
  uint8_t productStringIndex = 0; // Preserve the descriptor index for product identity.
  uint8_t serialStringIndex = 0; // Preserve the descriptor index for cable identity.
  uint8_t pendingStringIndex = 0; // Track the descriptor request currently in flight.
  uint8_t controlStep = 0; // Advance the bounded FTDI line configuration sequence.
  uint16_t baudDivisor = 0x809C; // Default to 19200 baud for VE.Direct until a protocol selects otherwise.
  String product; // Preserve the USB product descriptor for protocol routing.
  String serial; // Preserve the USB serial descriptor for stable identity.
  usb_transfer_t *receiveTransfer = nullptr; // Own one reusable bulk receive transfer.
  usb_transfer_t *controlTransfer = nullptr; // Own one reusable setup/descriptor transfer.
};

static std::array<FtdiUsbPort, FTDI_USB_MAX_DEVICES> ftdiPorts; // Keep every attached cable independent.
static usb_host_client_handle_t ftdiClient = nullptr; // Own the registered asynchronous USB client.
static TaskHandle_t ftdiTaskHandle = nullptr; // Keep the USB host event task handle for diagnostics.
static std::atomic<bool> ftdiHostTaskFailed{false}; // Publish a suspended startup failure for safe cleanup by the main owner.
static bool ftdiHostReady = false; // Separate host-stack installation from cable presence.
static FtdiUsbAttachCallback ftdiAttachCallback = nullptr; // Route a classified device to its protocol owner.
static FtdiUsbDataCallback ftdiDataCallback = nullptr; // Route payload bytes after FTDI status removal.
static FtdiUsbDetachCallback ftdiDetachCallback = nullptr; // Notify the protocol owner before teardown.

// Fixed messages cross the task boundary. Firmware strings, state and logs
// are only touched when the main/state owner drains these events.
constexpr size_t FTDI_EVENT_BYTES = 64;
constexpr size_t FTDI_WRITE_BYTES = 256;
constexpr uint8_t FTDI_EVENT_QUEUE_LENGTH = 24;
constexpr uint8_t FTDI_REQUEST_QUEUE_LENGTH = 8;
constexpr uint8_t FTDI_MAX_PENDING_WRITES = 4; // Bound in-flight heap allocation even if an OUT endpoint stops completing.
enum class FtdiEventKind : uint8_t { ATTACH, DATA, DETACH };
struct FtdiEvent {
  FtdiEventKind kind{};
  uint8_t slot = 0;
  uint8_t deviceAddress = 0;
  uint16_t length = 0;
  uint16_t vendorId = 0, productId = 0;
  uint32_t generation = 0;
  char product[64] = {}, serial[64] = {};
  uint8_t bytes[FTDI_EVENT_BYTES] = {}; // Keep FTDI payload storage bounded across the task boundary.
  FtdiUsbInterfaceDescriptor descriptor{};
}; // Retain the bounded generic FTDI event payload.
enum class FtdiRequestKind : uint8_t { ATTACH_REPLY, WRITE, ROOT_POWER_CYCLE }; // Identify requests processed by the USB host owner.
struct FtdiRequest {
  FtdiRequestKind kind{};
  uint8_t slot = 0;
  uint16_t length = 0;
  uint32_t generation = 0, baud = 0;
  uint8_t bytes[FTDI_WRITE_BYTES] = {};
  uint8_t setup[8] = {}; // Carry one standard USB setup packet without dynamic allocation.
};
struct FtdiPortSnapshot {
  bool present = false, online = false, closing = false;
  uint8_t address = 0, interfaceNumber = 0, endpointIn = 0, endpointOut = 0;
  uint16_t vendorId = 0, productId = 0;
  uint32_t generation = 0;
  char product[64] = {}, serial[64] = {};
};
struct FtdiHostSnapshot {
  const char *stage = "not_started";
  int32_t error = 0, cleanupError = 0, core = -1, lastTransferStatus = -1;
  uint32_t heartbeatMs = 0, stackSampledMs = 0, stackHighWaterBytes = 0;
  uint32_t eventOverflows = 0, requestOverflows = 0, staleMessages = 0;
  uint32_t transferFailures = 0, receivedBytes = 0, completedWrites = 0;
  uint32_t deviceEvents = 0, descriptorReads = 0, existingDeviceCount = 0; // Distinguish host enumeration from FTDI classification.
  uint16_t lastVendorId = 0, lastProductId = 0; // Retain only non-secret descriptor identifiers from the last observed device.
  uint32_t rootPortStatus = 0, rootPortSampledMs = 0; // Retain the last read-only host-port sample separately from device enumeration.
  const char *rootPowerCycleState = "idle"; // Report the asynchronous root-port recovery state without claiming physical VBUS control.
  int32_t rootPowerCycleOffError = 0, rootPowerCycleOnError = 0; // Preserve exact SDK results for both power transitions.
  uint32_t rootPowerCycleRequestedMs = 0, rootPowerCycleCompletedMs = 0; // Bound the recovery timeline in diagnostics.
  uint32_t usbWrapOtgConfig = 0, rtcUsbConfig = 0, usbDmPinConfig = 0, usbDpPinConfig = 0; // Retain read-only PHY and GPIO state for the same host sample.
  std::array<FtdiPortSnapshot, FTDI_USB_MAX_DEVICES> ports{}; // Keep one snapshot for each bounded FTDI function.
};
static FtdiHostSnapshot hostSnapshot;
static portMUX_TYPE ftdiSnapshotMux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t ftdiEventQueue = nullptr, ftdiRequestQueue = nullptr;
static StaticQueue_t ftdiEventQueueControl{}, ftdiRequestQueueControl{}; // Keep FreeRTOS queue control blocks in internal static storage.
static uint8_t *ftdiEventQueueStorage = nullptr, *ftdiRequestQueueStorage = nullptr; // Own external queue payload storage until startup cleanup.

static void releaseFtdiStartupQueues() { // Release both queues only when no host task was started.
  if (ftdiEventQueue) { vQueueDelete(ftdiEventQueue); ftdiEventQueue = nullptr; } // Retire the event queue before releasing its backing storage.
  if (ftdiRequestQueue) { vQueueDelete(ftdiRequestQueue); ftdiRequestQueue = nullptr; } // Retire the request queue before releasing its backing storage.
  heap_caps_free(ftdiEventQueueStorage); ftdiEventQueueStorage = nullptr; // Reclaim the event payloads after queue deletion.
  heap_caps_free(ftdiRequestQueueStorage); ftdiRequestQueueStorage = nullptr; // Reclaim the request payloads after queue deletion.
}
static uint32_t nextPortGeneration = 0;
static bool ftdiStartAttempted = false;
static std::array<FtdiPortSnapshot, FTDI_USB_MAX_DEVICES> callbackPorts; // Main-owner state only.
static uint8_t rootPowerCyclePhase = 0; // Keep the asynchronous recovery sequence owned by the host task.
static uint32_t rootPowerCycleOnAtMs = 0; // Allow the host library to process the off transition before powering on.
static bool rootPowerCyclePending = false; // Reserve one action across the command and host-owner tasks.

static bool rootPowerCycleHasActiveWork() { // Refuse recovery whenever any device or transfer is owned by this host.
  for (const FtdiUsbPort &port : ftdiPorts) if (port.allocated || port.receivePending || port.controlPending || port.pendingWrites) return true; // Preserve every FTDI device and transfer boundary.
  usb_host_lib_info_t info{}; // Check all SDK-owned devices, including hubs that do not appear in protocol slots.
  if (usb_host_lib_info(&info) != ESP_OK || info.num_devices != 0) return true; // Refuse when the host cannot establish that every device is absent.
  if (uxQueueMessagesWaiting(ftdiRequestQueue) != 0) return true; // Do not interrupt pending USB operations queued behind this request.
#if defined(CONFIG_IDF_TARGET_ESP32S3) // Read the current root status directly rather than an aged diagnostic snapshot.
  return (USB_DWC.hprt_reg.val & 1U) != 0; // Refuse a live connection even while enumeration is still in progress.
#else // An unverified target cannot prove that the port is idle.
  return true; // Preserve all devices on unsupported host-controller layouts.
#endif
}

static void finishRootPowerCycle(const char *state, esp_err_t offError, esp_err_t onError) { // Publish exact SDK outcomes at the end of the host-owned action.
  portENTER_CRITICAL(&ftdiSnapshotMux); // Serialize the result with diagnostics snapshots.
  hostSnapshot.rootPowerCycleState = state; // Preserve a stable literal state for the JSON router.
  hostSnapshot.rootPowerCycleOffError = offError; // Keep the OFF API result separately from the ON result.
  hostSnapshot.rootPowerCycleOnError = onError; // Keep the ON API result separately from the OFF result.
  hostSnapshot.rootPowerCycleCompletedMs = millis(); // Record the completion boundary without claiming physical VBUS.
  rootPowerCyclePending = false; // Release the command reservation only after publishing the final result.
  portEXIT_CRITICAL(&ftdiSnapshotMux); // Release the diagnostic snapshot boundary.
  rootPowerCyclePhase = 0; // Permit a later request after this sequence is complete.
}

static void serviceRootPowerCycle() { // Execute queued power transitions only inside the USB host-owner task.
  if (rootPowerCyclePhase == 0) return; // Leave the host task responsive when no recovery is queued.
  if (rootPowerCyclePhase == 1) { // Wait for the OFF action to be handled before requesting ON.
    if (static_cast<int32_t>(millis() - rootPowerCycleOnAtMs) < 0) return; // Keep the bounded inter-phase delay nonblocking.
    const esp_err_t onResult = usb_host_lib_set_root_port_power(true); // Use the supported ESP-IDF root-port API, never controller registers or GPIOs.
    finishRootPowerCycle(onResult == ESP_OK ? "succeeded" : "on_failed", ESP_OK, onResult); // Report the exact ON result and preserve physical-power uncertainty.
    return;
  }
  if (rootPowerCycleHasActiveWork()) { // Recheck ownership before the destructive OFF operation.
    finishRootPowerCycle("refused_active", ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE); // Refuse without disconnecting an active device or transfer.
    return; // Leave existing USB traffic untouched.
  }
  const esp_err_t offResult = usb_host_lib_set_root_port_power(false); // Request root-port power OFF through the ESP-IDF host library.
  if (offResult != ESP_OK) { // Do not issue ON when OFF was not accepted.
    finishRootPowerCycle("off_failed", offResult, ESP_ERR_INVALID_STATE); // Preserve the exact failure and mark ON as not attempted.
    return;
  }
  rootPowerCyclePhase = 1; // Advance to the host-owned ON phase.
  rootPowerCycleOnAtMs = millis() + 100; // Bound a short nonblocking interval for the library to process the disconnect.
  portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.rootPowerCycleState = "off_wait"; portEXIT_CRITICAL(&ftdiSnapshotMux); // Report the OFF interval without claiming a physical power change.
}

static void setHostStage(const char *stage, esp_err_t error = ESP_OK) {
  portENTER_CRITICAL(&ftdiSnapshotMux);
  hostSnapshot.stage = stage;
  hostSnapshot.error = error;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
}

static void publishPort(FtdiUsbPort *port) {
  FtdiPortSnapshot snapshot{};
  snapshot.present = port->allocated && !port->closing;
  snapshot.online = snapshot.present && port->online && port->lineConfigured;
  snapshot.closing = port->closing;
  snapshot.generation = port->generation;
  snapshot.address = port->address;
  snapshot.vendorId = port->vendorId;
  snapshot.productId = port->productId;
  snapshot.interfaceNumber = port->interfaceNumber;
  snapshot.endpointIn = port->endpointIn;
  snapshot.endpointOut = port->endpointOut;
  strlcpy(snapshot.product, port->product.c_str(), sizeof(snapshot.product));
  strlcpy(snapshot.serial, port->serial.c_str(), sizeof(snapshot.serial));
  portENTER_CRITICAL(&ftdiSnapshotMux);
  hostSnapshot.ports[port - ftdiPorts.data()] = snapshot;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
}

static void noteTransferStatus(int32_t status) {
  portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.lastTransferStatus = status; portEXIT_CRITICAL(&ftdiSnapshotMux);
}

static void noteTransferFailure(esp_err_t error) {
  portENTER_CRITICAL(&ftdiSnapshotMux);
  ++hostSnapshot.transferFailures;
  hostSnapshot.error = error;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
}

static bool queueEvent(const FtdiEvent &event) {
  if (ftdiEventQueue && xQueueSend(ftdiEventQueue, &event, 0) == pdTRUE) return true;
  portENTER_CRITICAL(&ftdiSnapshotMux);
  ++hostSnapshot.eventOverflows;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
  return false;
}

static void markPortClosing(FtdiUsbPort *port) {
  if (!port || !port->allocated || port->closing) return;
  port->online = false;
  port->closing = true;
  publishPort(port); // The main owner can always observe detach even if its queue is full.
  FtdiEvent event{};
  event.kind = FtdiEventKind::DETACH;
  event.slot = static_cast<uint8_t>(port - ftdiPorts.data());
  event.generation = port->generation;
  queueEvent(event);
}

static void requestClassification(FtdiUsbPort *port) {
  if (!port || !port->online || port->closing) return;
  FtdiEvent event{};
  event.kind = FtdiEventKind::ATTACH;
  event.slot = static_cast<uint8_t>(port - ftdiPorts.data());
  event.generation = port->generation;
  strlcpy(event.product, port->product.c_str(), sizeof(event.product));
  strlcpy(event.serial, port->serial.c_str(), sizeof(event.serial));
  port->awaitingClassification = true;
  port->classificationStartedMs = millis();
  publishPort(port);
  if (!queueEvent(event)) markPortClosing(port); // Drop the connection, never deliver a partial protocol stream.
}

static void submitReceive(FtdiUsbPort *port); // Continue a bulk receive after each callback.
static void startControl(FtdiUsbPort *port); // Configure the FTDI line protocol before data flows.
static void requestString(FtdiUsbPort *port, uint8_t stringIndex); // Read product and serial descriptors.
static void controlComplete(usb_transfer_t *transfer); // Advance setup and descriptor callbacks.
static void receiveComplete(usb_transfer_t *transfer); // Remove FTDI status bytes and publish payload.
static void openDevice(uint8_t address); // Claim a newly enumerated FTDI interface.
static void closeDevice(usb_device_handle_t device); // Release a removed FTDI interface.
static void rejectDevice(FtdiUsbPort *port); // Release a descriptor-rejected record without leaking a host slot.
static void clientEvent(const usb_host_client_event_msg_t *event, void *arg); // Process host hot-plug events.

void ftdiUsbSetCallbacks(FtdiUsbAttachCallback attach, FtdiUsbDataCallback data, FtdiUsbDetachCallback detach) { // Register protocol-neutral owners before host startup.
  ftdiAttachCallback = attach; // Store the attach classifier and baud selector.
  ftdiDataCallback = data; // Store the received-byte sink.
  ftdiDetachCallback = detach; // Store the detach notification sink.
}

static void configureControlPacket(FtdiUsbPort *port, uint8_t request, uint16_t value, uint16_t index) { // Build one FTDI vendor setup packet.
  usb_setup_packet_t *setup = reinterpret_cast<usb_setup_packet_t *>(port->controlTransfer->data_buffer); // Reuse the bounded control transfer buffer.
  setup->bmRequestType = 0x40; // Address a vendor device-out request.
  setup->bRequest = request; // Select the FTDI SIO control request.
  setup->wValue = value; // Carry the reset, baud, line, or latency value.
  setup->wIndex = index; // Select the FTDI interface.
  setup->wLength = 0; // These configuration requests carry no data phase.
  port->controlTransfer->device_handle = port->device; // Keep the target handle on the transfer.
  port->controlTransfer->bEndpointAddress = 0; // Control transfers use endpoint zero.
  port->controlTransfer->num_bytes = sizeof(usb_setup_packet_t); // Submit exactly the setup packet.
}

static void startControl(FtdiUsbPort *port) { // Apply reset, baud, framing, and latency in a fixed sequence.
  if (!port || !port->online) return; // Stop when the cable disappeared during setup.
  const uint16_t interfaceIndex = static_cast<uint16_t>(port->interfaceNumber + 1); // FTDI indexes interfaces from one for vendor requests.
  switch (port->controlStep) { // Select the next setup request.
    case 0: configureControlPacket(port, 0, 0, interfaceIndex); break; // Reset the FTDI channel.
    case 1: configureControlPacket(port, 3, port->baudDivisor, interfaceIndex); break; // Select the protocol baud.
    case 2: configureControlPacket(port, 4, port->baudDivisor == 0x4130 ? 0x1008 : 8, interfaceIndex); break; // Use 8N2 for the 9600-baud UMC-1 role and retain 8N1 for Victron cables.
    case 3: configureControlPacket(port, 2, 0, interfaceIndex); break; // Disable hardware and software flow control.
    case 4: configureControlPacket(port, 9, 2, interfaceIndex); break; // Reduce latency without changing protocol bytes.
    default: port->lineConfigured = true; publishPort(port); submitReceive(port); return;
  }
  port->controlTransfer->callback = controlComplete; // Return setup completion to this module.
  port->controlTransfer->context = port; // Recover the owning device record in the callback.
  const esp_err_t result = usb_host_transfer_submit_control(ftdiClient, port->controlTransfer);
  port->controlPending = result == ESP_OK;
  if (result != ESP_OK) { noteTransferFailure(result); markPortClosing(port); } // Invalidate a failed setup rather than guessing transport health.
}

static void requestString(FtdiUsbPort *port, uint8_t stringIndex) { // Read one UTF-16LE USB string descriptor.
  if (!port || !port->online) return;
  if (!stringIndex) { requestClassification(port); return; } // Continue with line setup when no string exists.
  usb_setup_packet_t *setup = reinterpret_cast<usb_setup_packet_t *>(port->controlTransfer->data_buffer); // Reuse the control transfer buffer.
  setup->bmRequestType = 0x80; // Address a standard device-in descriptor request.
  setup->bRequest = USB_B_REQUEST_GET_DESCRIPTOR; // Request a standard descriptor.
  setup->wValue = static_cast<uint16_t>(USB_B_DESCRIPTOR_TYPE_STRING) << 8 | stringIndex; // Select the string descriptor.
  setup->wIndex = 0x0409; // Request the English descriptor table used by commissioned cables.
  setup->wLength = 126; // Bound the UTF-16LE descriptor response.
  port->pendingStringIndex = stringIndex; // Remember which field receives this response.
  port->controlTransfer->device_handle = port->device; // Keep the target handle on the transfer.
  port->controlTransfer->bEndpointAddress = 0; // Control transfers use endpoint zero.
  port->controlTransfer->num_bytes = sizeof(usb_setup_packet_t) + setup->wLength; // Include setup and response storage.
  port->controlTransfer->callback = controlComplete; // Return descriptor completion to this module.
  port->controlTransfer->context = port; // Recover the owning device record in the callback.
  const esp_err_t result = usb_host_transfer_submit_control(ftdiClient, port->controlTransfer);
  port->controlPending = result == ESP_OK;
  if (result != ESP_OK) { port->pendingStringIndex = 0; noteTransferFailure(result); markPortClosing(port); } // Reject a failed descriptor transaction.
}

static void controlComplete(usb_transfer_t *transfer) { // Advance descriptor reads and line setup.
  FtdiUsbPort *port = static_cast<FtdiUsbPort *>(transfer->context); // Recover the owning device record.
  noteTransferStatus(static_cast<int32_t>(transfer->status));
  if (port) port->controlPending = false;
  if (!port || !port->online || transfer->status != USB_TRANSFER_STATUS_COMPLETED) { if (port) { if (!port->closing) noteTransferFailure(ESP_FAIL); markPortClosing(port); } return; } // Invalidate failed control traffic.
  if (port->pendingStringIndex) { // Decode a descriptor before protocol classification.
    String decoded; // Keep the ASCII-compatible descriptor in a bounded String.
    const size_t setupBytes = sizeof(usb_setup_packet_t); // Skip the setup packet echoed in the response buffer.
    if (transfer->actual_num_bytes > static_cast<int>(setupBytes + 2)) { // Require a complete descriptor header.
      const uint8_t *descriptor = transfer->data_buffer + setupBytes; // Point at the returned descriptor.
      const size_t descriptorBytes = min(static_cast<size_t>(descriptor[0]), static_cast<size_t>(transfer->actual_num_bytes) - setupBytes); // Respect both descriptor and transfer bounds.
      if (descriptorBytes >= 2 && descriptor[1] == USB_B_DESCRIPTOR_TYPE_STRING) { // Accept only string descriptors.
        for (size_t offset = 2; offset + 1 < descriptorBytes; offset += 2) if (descriptor[offset]) decoded += static_cast<char>(descriptor[offset]); // Retain low ASCII bytes from UTF-16LE.
      }
    }
    if (port->pendingStringIndex == port->productStringIndex) port->product = decoded; // Store the product identity.
    else if (port->pendingStringIndex == port->serialStringIndex) port->serial = decoded; // Store the cable serial identity.
    port->pendingStringIndex = 0; // Mark the descriptor request complete.
    if (port->product.length() && port->serialStringIndex && !port->serial.length()) requestString(port, port->serialStringIndex); // Read serial after product.
    else { // Classify and configure only after all identities are available.
      requestClassification(port); // Firmware-owned classification runs in the queued main-owner callback.
    }
    return; // Do not advance line setup in the same callback.
  }
  ++port->controlStep; // Advance to the next FTDI setup request.
  startControl(port); // Continue or begin receive transfers.
}

static void submitReceive(FtdiUsbPort *port) { // Keep one bulk IN transfer active for this cable.
  if (!port || !port->receiveTransfer || !port->online) return; // Stop when the endpoint is unavailable.
  port->receiveTransfer->device_handle = port->device; // Keep the target handle on the transfer.
  port->receiveTransfer->bEndpointAddress = port->endpointIn; // Read from the discovered bulk IN endpoint.
  port->receiveTransfer->num_bytes = port->receiveTransfer->data_buffer_size; // Fill the bounded receive buffer.
  port->receiveTransfer->callback = receiveComplete; // Return bytes to this module.
  port->receiveTransfer->context = port; // Recover the owning device record.
  const esp_err_t result = usb_host_transfer_submit(port->receiveTransfer);
  port->receivePending = result == ESP_OK;
  if (result != ESP_OK) { noteTransferFailure(result); markPortClosing(port); } // Invalidate a failed endpoint submit.
}

static void receiveComplete(usb_transfer_t *transfer) { // Strip FTDI modem status and publish protocol payload.
  FtdiUsbPort *port = static_cast<FtdiUsbPort *>(transfer->context); // Recover the owning device record.
  noteTransferStatus(static_cast<int32_t>(transfer->status));
  if (port) port->receivePending = false;
  if (!port || !port->online) return; // Stop when the device was removed.
  if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) { noteTransferFailure(ESP_FAIL); markPortClosing(port); return; }
  if (transfer->status == USB_TRANSFER_STATUS_COMPLETED && transfer->actual_num_bytes > 2) { // Require a valid FTDI packet and registered consumer.
    size_t offset = 0; // Walk each FTDI USB bulk packet.
    while (offset < static_cast<size_t>(transfer->actual_num_bytes)) { // Handle short packets behind a high-speed endpoint.
      const size_t packetLength = min(static_cast<size_t>(port->endpointInMps), static_cast<size_t>(transfer->actual_num_bytes) - offset); // Bound this packet to its negotiated size.
      if (packetLength > 2) {
        FtdiEvent event{};
        event.kind = FtdiEventKind::DATA;
        event.slot = static_cast<uint8_t>(port - ftdiPorts.data());
        event.generation = port->generation;
        event.length = static_cast<uint16_t>(packetLength - 2);
        if (event.length > sizeof(event.bytes)) { noteTransferFailure(ESP_ERR_INVALID_SIZE); markPortClosing(port); return; }
        memcpy(event.bytes, transfer->data_buffer + offset + 2, event.length);
        if (!queueEvent(event)) { markPortClosing(port); return; }
        portENTER_CRITICAL(&ftdiSnapshotMux);
        hostSnapshot.receivedBytes += event.length;
        portEXIT_CRITICAL(&ftdiSnapshotMux);
      } // Remove the two FTDI status bytes.
      offset += packetLength; // Advance to the next packet.
    }
  }
  if (port->online) submitReceive(port); // Keep the stream alive after the callback returns.
}

static void openDevice(uint8_t address) { // Open one device and claim only the commissioned FTDI interface.
  for (const FtdiUsbPort &port : ftdiPorts) if (port.allocated && port.address == address) return; // Ignore an event for an FTDI device already owned by the startup scan.
  usb_device_handle_t openedDevice = nullptr; // Open before slot allocation so a powered hub can expose multiple FTDI devices.
  if (usb_host_device_open(ftdiClient, address, &openedDevice) != ESP_OK) return; // Stop when the host stack rejects this device address.
  const usb_device_desc_t *deviceDescriptor = nullptr; // Point at the standard USB device descriptor.
  const esp_err_t descriptorResult = usb_host_get_device_descriptor(openedDevice, &deviceDescriptor); // Read only the standard device descriptor before any interface claim.
  if (descriptorResult != ESP_OK || !deviceDescriptor) { noteTransferFailure(descriptorResult != ESP_OK ? descriptorResult : ESP_FAIL); usb_host_device_close(ftdiClient, openedDevice); return; } // Close an unreadable device without assigning ownership.
  const uint16_t vendorId = deviceDescriptor->idVendor; // Preserve the standard vendor identifier for classification.
  const uint16_t productId = deviceDescriptor->idProduct; // Preserve the standard product identifier for classification.
  portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.descriptorReads; hostSnapshot.lastVendorId = vendorId; hostSnapshot.lastProductId = productId; portEXIT_CRITICAL(&ftdiSnapshotMux); // Publish the raw identity before applying supported-device filters.
  if (vendorId != 0x0403 || productId != 0x6015) { // Keep every non-FTDI device out of the existing FTDI slots.
    usb_host_device_close(ftdiClient, openedDevice); // Release unrelated non-FTDI devices after identity inspection.
    return; // Preserve existing FTDI protocol ownership and reject all other classes.
  }
  FtdiUsbPort *port = nullptr; // Keep the first available bounded FTDI slot.
  for (FtdiUsbPort &candidate : ftdiPorts) if (!candidate.allocated) { port = &candidate; candidate = FtdiUsbPort{}; candidate.allocated = true; candidate.generation = ++nextPortGeneration; break; } // Allocate without reusing an active FTDI record.
  if (!port) { usb_host_device_close(ftdiClient, openedDevice); return; } // Reject FTDI over-capacity without stealing a protocol role.
  port->address = address; // Preserve the host address for FTDI diagnostics.
  port->device = openedDevice; // Transfer the already-opened FTDI handle into its owned slot.
  port->vendorId = vendorId; port->productId = productId; // Preserve the measured FTDI identity.
  port->productStringIndex = deviceDescriptor->iProduct; // Preserve the product descriptor index.
  port->serialStringIndex = deviceDescriptor->iSerialNumber; // Preserve the serial descriptor index.
  const usb_config_desc_t *config = nullptr; // Point at the active configuration descriptor.
  if (usb_host_get_active_config_descriptor(port->device, &config) != ESP_OK) { usb_host_device_close(ftdiClient, port->device); port->allocated = false; return; } // Reject a device without a readable configuration.
  const uint8_t *raw = reinterpret_cast<const uint8_t *>(config); // Walk descriptor bytes without assuming a class layout.
  uint8_t currentInterface = 0xFF; // Keep the interface that owns the bulk endpoints.
  for (uint16_t offset = 0; offset + 2 <= config->wTotalLength;) { // Walk the complete active descriptor set.
    const uint8_t descriptorLength = raw[offset]; // Read this descriptor's bounded length.
    const uint8_t descriptorType = raw[offset + 1]; // Read this descriptor's type.
    if (!descriptorLength || offset + descriptorLength > config->wTotalLength) break; // Stop on malformed descriptor lengths.
    if (descriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE && descriptorLength >= 9) { currentInterface = raw[offset + 2]; port->endpointIn = 0; port->endpointOut = 0; } // Track the active interface number.
    else if (descriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT && descriptorLength >= 7 && (raw[offset + 3] & 0x03) == 2) { const uint8_t endpoint = raw[offset + 2]; port->interfaceNumber = currentInterface; if (endpoint & 0x80) { port->endpointIn = endpoint; port->endpointInMps = raw[offset + 4] | (raw[offset + 5] << 8); } else port->endpointOut = endpoint; } // Capture bulk endpoints only.
    if (port->endpointIn && port->endpointOut) break; // Require one matched pair on the same interface.
    offset += descriptorLength; // Advance to the next descriptor.
  }
  if (!port->endpointIn || !port->endpointOut || port->endpointInMps < 8 || port->endpointInMps > 64 || currentInterface == 0xFF || usb_host_interface_claim(ftdiClient, port->device, port->interfaceNumber, 0) != ESP_OK) { usb_host_device_close(ftdiClient, port->device); port->allocated = false; return; } // Reject incomplete or unavailable interfaces.
  port->interfaceClaimed = true;
  if (usb_host_transfer_alloc(max<uint16_t>(64, port->endpointInMps), 0, &port->receiveTransfer) != ESP_OK || usb_host_transfer_alloc(sizeof(usb_setup_packet_t) + 126, 0, &port->controlTransfer) != ESP_OK) { markPortClosing(port); return; } // Defer partial-allocation cleanup to the host owner.
  port->online = true; // The host owns the interface while the product descriptor is classified.
  requestString(port, port->productStringIndex); // Read the product before selecting protocol baud.
}

static void closeDevice(usb_device_handle_t device) { // Never free a transfer while its completion is still pending.
  for (FtdiUsbPort &port : ftdiPorts) if (port.allocated && port.device == device) { markPortClosing(&port); return; }
}

static void rejectDevice(FtdiUsbPort *port) { markPortClosing(port); }

static void serviceClosingPorts() {
  for (FtdiUsbPort &port : ftdiPorts) {
    if (!port.allocated || !port.closing) continue;
    if (!port.closeFlushed) {
      port.closeFlushed = true;
      if (port.interfaceClaimed) {
        if (port.endpointIn) { usb_host_endpoint_halt(port.device, port.endpointIn); usb_host_endpoint_flush(port.device, port.endpointIn); }
        if (port.endpointOut) { usb_host_endpoint_halt(port.device, port.endpointOut); usb_host_endpoint_flush(port.device, port.endpointOut); }
      }
    }
    // Completion callbacks clear these flags. Keep the slot reserved while a
    // canceled transfer could still refer to it; other ports keep running.
    if (port.receivePending || port.controlPending || port.pendingWrites) continue;
    if (port.receiveTransfer) { usb_host_transfer_free(port.receiveTransfer); port.receiveTransfer = nullptr; }
    if (port.controlTransfer) { usb_host_transfer_free(port.controlTransfer); port.controlTransfer = nullptr; }
    if (port.interfaceClaimed) {
      const esp_err_t result = usb_host_interface_release(ftdiClient, port.device, port.interfaceNumber);
      if (result != ESP_OK) { noteTransferFailure(result); continue; }
      port.interfaceClaimed = false;
    }
    const esp_err_t result = usb_host_device_close(ftdiClient, port.device);
    if (result != ESP_OK) { noteTransferFailure(result); continue; }
    port.allocated = false;
    port.closing = false;
    publishPort(&port); // Preserve the last descriptors for diagnosis, with present=false.
  }
}

static void writeComplete(usb_transfer_t *transfer) {
  noteTransferStatus(static_cast<int32_t>(transfer->status));
  FtdiUsbPort *port = static_cast<FtdiUsbPort *>(transfer->context);
  if (port && port->pendingWrites) --port->pendingWrites;
  if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) noteTransferFailure(ESP_FAIL);
  else { portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.completedWrites; portEXIT_CRITICAL(&ftdiSnapshotMux); }
  usb_host_transfer_free(transfer);
}

static void serviceHostRequests() {
  FtdiRequest request{};
  for (uint8_t count = 0; count < FTDI_REQUEST_QUEUE_LENGTH && xQueueReceive(ftdiRequestQueue, &request, 0) == pdTRUE; ++count) {
    if (request.kind == FtdiRequestKind::ROOT_POWER_CYCLE) { // Keep root-port recovery inside the host-owner task.
      if (rootPowerCyclePhase != 0) { // Refuse overlapping recovery requests without changing USB state.
        continue; // Keep the existing cycle's status and reservation until its own completion.
      } else if (rootPowerCycleHasActiveWork()) { // Refuse any active device, transfer, or HPRT connection.
        finishRootPowerCycle("refused_active", ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE); // Release admission and report the refusal without touching USB traffic.
      } else { // Schedule the idle port recovery.
        rootPowerCyclePhase = 2; // Schedule the OFF phase for the same host-owner service loop.
        portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.rootPowerCycleState = "queued"; hostSnapshot.rootPowerCycleOffError = 0; hostSnapshot.rootPowerCycleOnError = 0; hostSnapshot.rootPowerCycleRequestedMs = millis(); hostSnapshot.rootPowerCycleCompletedMs = 0; portEXIT_CRITICAL(&ftdiSnapshotMux); // Acknowledge only queue admission, not physical power.
      }
      continue; // Do not interpret the action request as a protocol slot request.
    }
    if (request.slot >= ftdiPorts.size()) continue;
    FtdiUsbPort &port = ftdiPorts[request.slot];
    if (!port.allocated || port.closing || port.generation != request.generation) {
      portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.staleMessages; portEXIT_CRITICAL(&ftdiSnapshotMux); continue;
    }
    if (request.kind == FtdiRequestKind::ATTACH_REPLY) {
      if (!port.awaitingClassification) continue;
      port.awaitingClassification = false;
      if (request.baud != 2400 && request.baud != 9600 && request.baud != 19200) { rejectDevice(&port); continue; }
      port.baudDivisor = request.baud == 2400 ? 0x04E2 : request.baud == 9600 ? 0x4130 : 0x809C;
      port.controlStep = 0;
      startControl(&port);
    } else if (port.online && port.lineConfigured && request.length && request.length <= FTDI_WRITE_BYTES) {
      if (port.pendingWrites >= FTDI_MAX_PENDING_WRITES) { noteTransferFailure(ESP_ERR_NO_MEM); continue; }
      usb_transfer_t *transfer = nullptr;
      esp_err_t result = usb_host_transfer_alloc(request.length, 0, &transfer);
      if (result != ESP_OK) { noteTransferFailure(result); continue; }
      memcpy(transfer->data_buffer, request.bytes, request.length);
      transfer->device_handle = port.device;
      transfer->bEndpointAddress = port.endpointOut;
      transfer->num_bytes = request.length;
      transfer->callback = writeComplete;
      transfer->context = &port;
      result = usb_host_transfer_submit(transfer);
      if (result != ESP_OK) { usb_host_transfer_free(transfer); noteTransferFailure(result); }
      else ++port.pendingWrites;
    }
  }
  for (FtdiUsbPort &port : ftdiPorts) if (port.awaitingClassification && !port.closing &&
      static_cast<uint32_t>(millis() - port.classificationStartedMs) > 5000) {
    noteTransferFailure(ESP_ERR_TIMEOUT); markPortClosing(&port);
  }
}

static void clientEvent(const usb_host_client_event_msg_t *event, void *) { // Dispatch asynchronous hot-plug messages.
  if (!event) return; // Ignore malformed callback input.
  if (event->event == USB_HOST_CLIENT_EVENT_NEW_DEV) { portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.deviceEvents; portEXIT_CRITICAL(&ftdiSnapshotMux); openDevice(event->new_dev.address); } // Count every host enumeration before classification or opening.
  else if (event->event == USB_HOST_CLIENT_EVENT_DEV_GONE) closeDevice(event->dev_gone.dev_hdl); // Close a removed device.
}

static void openAlreadyConnectedDevices() { // Discover devices enumerated before this client registered.
  constexpr int addressCapacity = 16; // Bound the startup query without creating a second heap-owned device list.
  uint8_t addresses[addressCapacity] = {}; // Keep the measured addresses in task-owned storage; this SDK query copies them on the CPU.
  int addressCount = 0; // Receive the number of addresses copied into the bounded list.
  const esp_err_t result = usb_host_device_addr_list_fill(addressCapacity, addresses, &addressCount); // Ask the SDK for devices that already existed at registration.
  if (result != ESP_OK) { noteTransferFailure(result); setHostStage("ready_existing_scan_failed", result); return; } // Preserve the exact scan error while keeping hot-plug service active.
  portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.existingDeviceCount = static_cast<uint32_t>(addressCount); portEXIT_CRITICAL(&ftdiSnapshotMux); // Publish the startup scan count independently from new-device events.
  for (int index = 0; index < addressCount; ++index) openDevice(addresses[index]); // Reuse the guarded descriptor and interface-claim path for every discovered device.
}

static void ftdiHostTask(void *) { // One task owns all USB handles, transfers and slot lifetimes.
  const uint32_t startedMs = millis();
  const int32_t hostCore = xPortGetCoreID();
  const uint32_t initialStack = uxTaskGetStackHighWaterMark(nullptr);
  portENTER_CRITICAL(&ftdiSnapshotMux);
  hostSnapshot.core = hostCore;
  hostSnapshot.heartbeatMs = startedMs;
  hostSnapshot.stackSampledMs = startedMs;
  hostSnapshot.stackHighWaterBytes = initialStack;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
  setHostStage("installing");
  usb_host_config_t hostConfig = {};
  hostConfig.skip_phy_setup = false; // The caller has already released native USB Serial.
  hostConfig.root_port_unpowered = false;
  hostConfig.intr_flags = ESP_INTR_FLAG_LEVEL1;
  esp_err_t result = usb_host_install(&hostConfig);
  if (result != ESP_OK) { setHostStage("install_failed", result); ftdiHostTaskFailed.store(true, std::memory_order_release); vTaskSuspend(nullptr); return; } // Leave task destruction to the owner after suspension.
  setHostStage("registering_client");
  usb_host_client_config_t clientConfig = {};
  clientConfig.is_synchronous = false;
  clientConfig.max_num_event_msg = 8;
  clientConfig.async.client_event_callback = clientEvent;
  result = usb_host_client_register(&clientConfig, &ftdiClient);
  if (result != ESP_OK) {
    setHostStage("client_register_failed", result);
    usb_host_device_free_all(); // No client owns a device when registration failed.
    for (uint8_t attempt = 0; attempt < 10; ++attempt) {
      uint32_t flags = 0; usb_host_lib_handle_events(pdMS_TO_TICKS(10), &flags);
      if (flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) break;
    }
    const esp_err_t cleanupResult = usb_host_uninstall();
    portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.cleanupError = cleanupResult; portEXIT_CRITICAL(&ftdiSnapshotMux);
    ftdiHostTaskFailed.store(true, std::memory_order_release); vTaskSuspend(nullptr); return; // Let the owner safely reclaim the suspended PSRAM stack.
  }
  portENTER_CRITICAL(&ftdiSnapshotMux); ftdiHostReady = true; hostSnapshot.core = xPortGetCoreID(); portEXIT_CRITICAL(&ftdiSnapshotMux);
  setHostStage("ready");
  openAlreadyConnectedDevices(); // Recover devices already enumerated before registration without claiming an absent phone.
  uint32_t lastStackSampleMs = 0;
  while (true) {
    const uint32_t now = millis();
    const bool sampleStack = !lastStackSampleMs || static_cast<uint32_t>(now - lastStackSampleMs) >= 1000;
    const uint32_t stackBytes = sampleStack ? uxTaskGetStackHighWaterMark(nullptr) : 0; // Sample the USB owner's actual minimum stack headroom.
#if defined(CONFIG_IDF_TARGET_ESP32S3) // Read the commissioned controller only after host initialization.
    const uint32_t rootPortStatus = sampleStack ? USB_DWC.hprt_reg.val : 0; // A register read does not acknowledge or clear the write-one-to-clear event bits.
    const uint32_t usbWrapOtgConfig = sampleStack ? USB_WRAP.otg_conf.val : 0; // Observe USB pad enable and internal PHY routing without changing either.
    const uint32_t rtcUsbConfig = sampleStack ? RTCCNTL.usb_conf.val : 0; // Observe the shared native USB PHY mux without reassigning it.
    const uint32_t usbDmPinConfig = sampleStack ? GPIO.pin[USB_INT_PHY0_DM_GPIO_NUM].val : 0; // Observe the native D- GPIO driver configuration.
    const uint32_t usbDpPinConfig = sampleStack ? GPIO.pin[USB_INT_PHY0_DP_GPIO_NUM].val : 0; // Observe the native D+ GPIO driver configuration.
#endif // Leave other targets without an unsupported hardware sample.
    portENTER_CRITICAL(&ftdiSnapshotMux);
    hostSnapshot.heartbeatMs = now;
    if (sampleStack) { hostSnapshot.stackHighWaterBytes = stackBytes; hostSnapshot.stackSampledMs = now; } // Publish the measured host task stack sample.
#if defined(CONFIG_IDF_TARGET_ESP32S3) // Publish only a real ESP32-S3 root-port sample.
    if (sampleStack) { hostSnapshot.rootPortStatus = rootPortStatus; hostSnapshot.rootPortSampledMs = now; } // Preserve one synchronized register snapshot without changing hardware.
    if (sampleStack) { hostSnapshot.usbWrapOtgConfig = usbWrapOtgConfig; hostSnapshot.rtcUsbConfig = rtcUsbConfig; hostSnapshot.usbDmPinConfig = usbDmPinConfig; hostSnapshot.usbDpPinConfig = usbDpPinConfig; } // Publish the PHY and pin readings with the same sample age.
#endif
    portEXIT_CRITICAL(&ftdiSnapshotMux);
    if (sampleStack) lastStackSampleMs = now;
    uint32_t flags = 0;
    const esp_err_t libraryResult = usb_host_lib_handle_events(pdMS_TO_TICKS(2), &flags);
    const esp_err_t clientResult = usb_host_client_handle_events(ftdiClient, pdMS_TO_TICKS(2));
    if ((libraryResult != ESP_OK && libraryResult != ESP_ERR_TIMEOUT) || (clientResult != ESP_OK && clientResult != ESP_ERR_TIMEOUT)) {
      noteTransferFailure(libraryResult != ESP_OK && libraryResult != ESP_ERR_TIMEOUT ? libraryResult : clientResult);
    }
    serviceHostRequests();
    serviceRootPowerCycle(); // Execute only the queued host-owner root-port transition.
    serviceClosingPorts();
    vTaskDelay(pdMS_TO_TICKS(1)); // Yield even during a sustained event stream.
  }
}

bool ftdiUsbBegin() {
  if (ftdiStartAttempted) return ftdiUsbReady(); // One attempt per boot; the caller owns the recovery/retry policy.
  ftdiStartAttempted = true;
  setHostStage("creating_queues");
  ftdiEventQueueStorage = static_cast<uint8_t *>(heap_caps_malloc(FTDI_EVENT_QUEUE_LENGTH * sizeof(FtdiEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Reserve task-only event payloads in PSRAM.
  ftdiRequestQueueStorage = static_cast<uint8_t *>(heap_caps_malloc(FTDI_REQUEST_QUEUE_LENGTH * sizeof(FtdiRequest), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Reserve task-only request payloads in PSRAM.
  if (ftdiEventQueueStorage) ftdiEventQueue = xQueueCreateStatic(FTDI_EVENT_QUEUE_LENGTH, sizeof(FtdiEvent), ftdiEventQueueStorage, &ftdiEventQueueControl); // Preserve the queue length and copies while using the external payload storage.
  if (ftdiRequestQueueStorage) ftdiRequestQueue = xQueueCreateStatic(FTDI_REQUEST_QUEUE_LENGTH, sizeof(FtdiRequest), ftdiRequestQueueStorage, &ftdiRequestQueueControl); // Keep request ownership and sizing unchanged.
  if (!ftdiEventQueue || !ftdiRequestQueue) {
    releaseFtdiStartupQueues(); // Release any partial queue allocation before reporting failure.
    setHostStage("queue_allocation_failed", ESP_ERR_NO_MEM); return false;
  }
  setHostStage("starting_task");
  const bool created = xTaskCreatePinnedToCoreWithCaps(ftdiHostTask, "ftdi-usb-host", 6144, nullptr, 3, &ftdiTaskHandle, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS; // Keep the unchanged host-task stack in PSRAM; the SDK allocates USB transfer buffers separately.
  if (!created) {
    releaseFtdiStartupQueues(); // No task owns either queue when task creation fails.
    setHostStage("task_creation_failed", ESP_ERR_NO_MEM);
  }
  return created; // Task creation does not prove host installation or any peripheral.
}

bool ftdiUsbReady() {
  portENTER_CRITICAL(&ftdiSnapshotMux); const bool ready = ftdiHostReady; portEXIT_CRITICAL(&ftdiSnapshotMux); return ready;
}

bool ftdiUsbOnline(uint8_t slot) {
  if (slot >= FTDI_USB_MAX_DEVICES) return false;
  portENTER_CRITICAL(&ftdiSnapshotMux); const bool online = hostSnapshot.ports[slot].online; portEXIT_CRITICAL(&ftdiSnapshotMux); return online;
}

bool ftdiUsbSend(uint8_t slot, const uint8_t *data, size_t length) {
  if (slot >= FTDI_USB_MAX_DEVICES || !data || !length || length > FTDI_WRITE_BYTES || !ftdiRequestQueue) return false;
  FtdiRequest request{};
  portENTER_CRITICAL(&ftdiSnapshotMux);
  const bool online = hostSnapshot.ports[slot].online;
  request.generation = hostSnapshot.ports[slot].generation;
  portEXIT_CRITICAL(&ftdiSnapshotMux);
  if (!online) return false;
  request.kind = FtdiRequestKind::WRITE;
  request.slot = slot;
  request.length = static_cast<uint16_t>(length);
  memcpy(request.bytes, data, length);
  if (xQueueSend(ftdiRequestQueue, &request, 0) == pdTRUE) return true;
  portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.requestOverflows; portEXIT_CRITICAL(&ftdiSnapshotMux);
  return false; // Queue acceptance is never protocol acknowledgement or field feedback.
}

bool ftdiUsbRequestRootPortPowerCycle() { // Queue a nonblocking root-port recovery action for the USB host owner.
  if (!ftdiUsbReady() || !ftdiRequestQueue) { // Refuse before host startup so native USB and network recovery remain untouched.
    portENTER_CRITICAL(&ftdiSnapshotMux); hostSnapshot.rootPowerCycleState = "host_not_ready"; hostSnapshot.rootPowerCycleOffError = ESP_ERR_INVALID_STATE; hostSnapshot.rootPowerCycleOnError = ESP_ERR_INVALID_STATE; hostSnapshot.rootPowerCycleCompletedMs = millis(); portEXIT_CRITICAL(&ftdiSnapshotMux); // Preserve the exact boundary failure for the remote diagnostic caller.
    return false; // No host-owner action was accepted.
  }
  portENTER_CRITICAL(&ftdiSnapshotMux); // Serialize command reservation against the host's completion publication.
  if (rootPowerCyclePending) { portEXIT_CRITICAL(&ftdiSnapshotMux); return false; } // Reject overlapping requests without overwriting the active result.
  rootPowerCyclePending = true; hostSnapshot.rootPowerCycleState = "queued"; hostSnapshot.rootPowerCycleRequestedMs = millis(); hostSnapshot.rootPowerCycleCompletedMs = 0; portEXIT_CRITICAL(&ftdiSnapshotMux); // Publish admission before the host can consume the request.
  FtdiRequest request{}; // Keep the action request fixed-size and independent of caller storage.
  request.kind = FtdiRequestKind::ROOT_POWER_CYCLE; // Route the request through the existing host-owner queue.
  if (xQueueSend(ftdiRequestQueue, &request, 0) == pdTRUE) return true; // Report queue admission only; completion is published asynchronously.
  portENTER_CRITICAL(&ftdiSnapshotMux); rootPowerCyclePending = false; ++hostSnapshot.requestOverflows; hostSnapshot.rootPowerCycleState = "queue_failed"; hostSnapshot.rootPowerCycleOffError = ESP_ERR_NO_MEM; hostSnapshot.rootPowerCycleOnError = ESP_ERR_INVALID_STATE; hostSnapshot.rootPowerCycleCompletedMs = millis(); portEXIT_CRITICAL(&ftdiSnapshotMux); // Preserve exact admission failure without touching USB hardware.
  return false; // Tell the diagnostic caller that no host-owner action was accepted.
}

static void invalidateMissingCallbacks() {
  std::array<FtdiPortSnapshot, FTDI_USB_MAX_DEVICES> current;
  portENTER_CRITICAL(&ftdiSnapshotMux); current = hostSnapshot.ports; portEXIT_CRITICAL(&ftdiSnapshotMux);
  for (uint8_t slot = 0; slot < callbackPorts.size(); ++slot) {
    FtdiPortSnapshot &previous = callbackPorts[slot];
    if (previous.present && (!current[slot].present || previous.generation != current[slot].generation)) {
      previous.present = false;
      if (ftdiDetachCallback) ftdiDetachCallback(slot, previous.product, previous.serial);
    }
  }
}

void ftdiUsbServiceCallbacks() {
  if (ftdiHostTaskFailed.load(std::memory_order_acquire) && ftdiTaskHandle && eTaskGetState(ftdiTaskHandle) == eSuspended) { vTaskDeleteWithCaps(ftdiTaskHandle); ftdiTaskHandle = nullptr; ftdiHostTaskFailed.store(false, std::memory_order_release); releaseFtdiStartupQueues(); } // Reclaim a failed host task only after it stopped using its stack and queues.
  if (!ftdiEventQueue) return;
  invalidateMissingCallbacks();
  FtdiEvent event{};
  for (uint8_t count = 0; count < FTDI_EVENT_QUEUE_LENGTH && xQueueReceive(ftdiEventQueue, &event, 0) == pdTRUE; ++count) {
    if (event.slot >= FTDI_USB_MAX_DEVICES) continue;
    FtdiPortSnapshot current;
    portENTER_CRITICAL(&ftdiSnapshotMux); current = hostSnapshot.ports[event.slot]; portEXIT_CRITICAL(&ftdiSnapshotMux);
    if (event.kind == FtdiEventKind::DETACH) { invalidateMissingCallbacks(); continue; }
    if (!current.present || current.generation != event.generation) {
      portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.staleMessages; portEXIT_CRITICAL(&ftdiSnapshotMux); continue;
    }
    FtdiPortSnapshot &active = callbackPorts[event.slot];
    if (event.kind == FtdiEventKind::ATTACH) {
      if (active.present && active.generation != event.generation && ftdiDetachCallback) ftdiDetachCallback(event.slot, active.product, active.serial);
      active = current;
      const uint32_t baud = ftdiAttachCallback ? ftdiAttachCallback(event.slot, event.product, event.serial) : 0;
      FtdiRequest request{};
      request.kind = FtdiRequestKind::ATTACH_REPLY; request.slot = event.slot; request.generation = event.generation; request.baud = baud;
      if (xQueueSend(ftdiRequestQueue, &request, 0) != pdTRUE) {
        portENTER_CRITICAL(&ftdiSnapshotMux); ++hostSnapshot.requestOverflows; portEXIT_CRITICAL(&ftdiSnapshotMux);
        // The host's bounded classification timeout closes a lost reply; main
        // state is invalidated immediately rather than claiming connection.
        active.present = false;
        if (ftdiDetachCallback) ftdiDetachCallback(event.slot, active.product, active.serial);
      }
    } else if (active.present && active.generation == event.generation && ftdiDataCallback) {
      ftdiDataCallback(event.slot, event.bytes, event.length);
    }
  }
  invalidateMissingCallbacks();
}

static String ftdiJsonText(const char *text) {
  String output("\"");
  for (size_t i = 0; text[i] && i < 64; ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '"' || c == '\\') output += '\\';
    output += c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?';
  }
  return output + '"';
}

String ftdiUsbDiagnosticsJson() {
  FtdiHostSnapshot snapshot;
  bool ready;
  portENTER_CRITICAL(&ftdiSnapshotMux); snapshot = hostSnapshot; ready = ftdiHostReady; portEXIT_CRITICAL(&ftdiSnapshotMux);
  String output;
  output.reserve(2200);
  output = String("{\"available\":true,\"stage\":") + ftdiJsonText(snapshot.stage) + ",\"ready\":" + (ready ? "true" : "false") +
      ",\"last_error_code\":" + snapshot.error + ",\"cleanup_error_code\":" + snapshot.cleanupError +
      ",\"last_transfer_status\":" + (snapshot.lastTransferStatus >= 0 ? String(snapshot.lastTransferStatus) : String("null")) +
      ",\"core\":" + (snapshot.core >= 0 ? String(snapshot.core) : String("null")) +
      ",\"heartbeat_age_ms\":" + (snapshot.core >= 0 ? String(static_cast<uint32_t>(millis() - snapshot.heartbeatMs)) : String("null")) +
      ",\"stack_high_water_bytes\":" + (snapshot.stackSampledMs ? String(snapshot.stackHighWaterBytes) : String("null")) +
      ",\"event_overflows\":" + snapshot.eventOverflows + ",\"request_overflows\":" + snapshot.requestOverflows +
      ",\"stale_messages_discarded\":" + snapshot.staleMessages + ",\"transfer_failures\":" + snapshot.transferFailures +
      ",\"received_payload_bytes\":" + snapshot.receivedBytes + ",\"completed_writes\":" + snapshot.completedWrites +
       ",\"device_events\":" + snapshot.deviceEvents + ",\"existing_device_count\":" + snapshot.existingDeviceCount + ",\"descriptor_reads\":" + snapshot.descriptorReads + ",\"last_vendor_id\":" + snapshot.lastVendorId + ",\"last_product_id\":" + snapshot.lastProductId + // Explain generic USB enumeration and FTDI classification.
      ",\"root_port_sampled\":" + (snapshot.rootPortSampledMs ? "true" : "false") + // Avoid interpreting an unsampled controller as a disconnected cable.
      ",\"phy_pad_enabled\":" + (snapshot.rootPortSampledMs ? ((snapshot.usbWrapOtgConfig & (1U << 18)) ? "true" : "false") : "null") + // Distinguish an enabled USB pad from a software-ready host.
      ",\"phy_internal_selected\":" + (snapshot.rootPortSampledMs ? ((snapshot.usbWrapOtgConfig & (1U << 2)) ? "false" : "true") : "null") + // Observe whether the USB wrapper selected its internal PHY.
      ",\"phy_mux_software_control\":" + (snapshot.rootPortSampledMs ? ((snapshot.rtcUsbConfig & USB_PHY_MUX_SOFTWARE_MASK) ? "true" : "false") : "null") + // Show whether software owns the native PHY selector.
      ",\"phy_mux_to_otg\":" + (snapshot.rootPortSampledMs ? ((snapshot.rtcUsbConfig & USB_PHY_MUX_OTG_MASK) ? "true" : "false") : "null") + // Show the software selector value without asserting physical connectivity.
      ",\"dm_gpio_open_drain\":" + (snapshot.rootPortSampledMs ? ((snapshot.usbDmPinConfig & (1U << 2)) ? "true" : "false") : "null") + // Expose any remaining serial-owned D- open-drain configuration.
      ",\"dp_gpio_open_drain\":" + (snapshot.rootPortSampledMs ? ((snapshot.usbDpPinConfig & (1U << 2)) ? "true" : "false") : "null") + // Expose any remaining serial-owned D+ open-drain configuration.
      ",\"root_port_connected\":" + (snapshot.rootPortSampledMs ? ((snapshot.rootPortStatus & 1U) ? "true" : "false") : "null") + // Report the controller's connection-status bit, not a claimed phone identity.
      ",\"root_port_enabled\":" + (snapshot.rootPortSampledMs ? ((snapshot.rootPortStatus & (1U << 2)) ? "true" : "false") : "null") + // Report whether the host controller enabled this port.
      ",\"root_port_power_requested\":" + (snapshot.rootPortSampledMs ? ((snapshot.rootPortStatus & (1U << 12)) ? "true" : "false") : "null") + // This software port bit does not measure connector VBUS.
      ",\"root_power_cycle_state\":" + ftdiJsonText(snapshot.rootPowerCycleState) + // Report asynchronous SDK action state without claiming physical VBUS switching.
      ",\"root_power_cycle_off_error\":" + snapshot.rootPowerCycleOffError + // Preserve the exact OFF API result.
      ",\"root_power_cycle_on_error\":" + snapshot.rootPowerCycleOnError + // Preserve the exact ON API result.
      ",\"root_power_cycle_requested_ms\":" + String(snapshot.rootPowerCycleRequestedMs) + // Expose request timing for delayed completion checks.
      ",\"root_power_cycle_completed_ms\":" + String(snapshot.rootPowerCycleCompletedMs) + // Expose completion timing without implying device enumeration.
      ",\"root_line_state\":" + (snapshot.rootPortSampledMs ? String((snapshot.rootPortStatus >> 10) & 3U) : String("null")) + // Report the raw two-bit line state without inventing physical cable details.
      ",\"root_port_sample_age_ms\":" + (snapshot.rootPortSampledMs ? String(static_cast<uint32_t>(millis() - snapshot.rootPortSampledMs)) : String("null")) + // Keep stale samples distinguishable from fresh hardware readings.
      ",\"callback_queue_capacity\":" + FTDI_EVENT_QUEUE_LENGTH + ",\"write_queue_capacity\":" + FTDI_REQUEST_QUEUE_LENGTH +
      ",\"devices\":[";
  unsigned presentCount = 0, onlineCount = 0;
  for (uint8_t slot = 0; slot < snapshot.ports.size(); ++slot) {
    const FtdiPortSnapshot &port = snapshot.ports[slot];
    if (slot) output += ',';
    if (port.present) ++presentCount;
    if (port.online) ++onlineCount;
    output += String("{\"slot\":") + slot + ",\"generation\":" + port.generation + ",\"present\":" + (port.present ? "true" : "false") +
        ",\"online\":" + (port.online ? "true" : "false") + ",\"closing\":" + (port.closing ? "true" : "false") +
        ",\"address\":" + port.address + ",\"vendor_id\":" + port.vendorId + ",\"product_id\":" + port.productId +
        ",\"interface\":" + port.interfaceNumber + ",\"endpoint_in\":" + port.endpointIn + ",\"endpoint_out\":" + port.endpointOut +
        ",\"product\":" + ftdiJsonText(port.product) + ",\"serial\":" + ftdiJsonText(port.serial) + '}';
  }
  return output + "],\"present_count\":" + presentCount + ",\"online_count\":" + onlineCount + '}';
}

#else

/* Arduino-ESP32 cores without the ESP-IDF USB host headers still build the
 * rest of Solstice. These explicit stubs preserve unavailable state and stop
 * callers from pretending that a workstation USB link proves a host cable. */
void ftdiUsbSetCallbacks(FtdiUsbAttachCallback, FtdiUsbDataCallback, FtdiUsbDetachCallback) {} // Keep callback registration inert until host support is installed.
bool ftdiUsbBegin() { return false; } // Report that this core cannot install the FTDI host.
void ftdiUsbServiceCallbacks() {}
String ftdiUsbDiagnosticsJson() { return "{\"available\":false,\"ready\":false,\"stage\":\"host_headers_unavailable\"}"; }
bool ftdiUsbReady() { return false; } // Keep host readiness false on unsupported cores.
bool ftdiUsbOnline(uint8_t) { return false; } // Keep every protocol endpoint unavailable.
bool ftdiUsbSend(uint8_t, const uint8_t *, size_t) { return false; } // Refuse writes without USB host support.
bool ftdiUsbRequestRootPortPowerCycle() { return false; } // Refuse root-port recovery when the ESP-IDF host API is unavailable.

#endif
