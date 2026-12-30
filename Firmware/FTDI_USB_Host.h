#pragma once

#include <Arduino.h> // Expose fixed-width types and the Arduino callback ABI.
#include <stddef.h> // Expose size_t for bounded payload transfers.

using FtdiUsbAttachCallback = uint32_t (*)(uint8_t slot, const char *product, const char *serial);
using FtdiUsbDataCallback = void (*)(uint8_t slot, const uint8_t *data, size_t length);
using FtdiUsbDetachCallback = void (*)(uint8_t slot, const char *product, const char *serial);
struct FtdiUsbInterfaceDescriptor { uint8_t interfaceNumber = 0, alternateSetting = 0, interfaceClass = 0, interfaceSubclass = 0, interfaceProtocol = 0, endpointIn = 0, endpointOut = 0; uint16_t endpointInMps = 0, endpointOutMps = 0; }; // Publish generic descriptor facts without vendor-specific ownership.

constexpr size_t FTDI_USB_MAX_DEVICES = 4; // Allow the configured Victron cable set behind one powered hub.

void ftdiUsbSetCallbacks(FtdiUsbAttachCallback attach, FtdiUsbDataCallback data, FtdiUsbDetachCallback detach); // Register protocol-neutral owners.
bool ftdiUsbBegin(); // Start the one shared FTDI host task.
bool ftdiUsbReady(); // Report USB host stack readiness, separate from cable presence.
bool ftdiUsbRequestRootPortPowerCycle(); // Queue one host-owner-only root-port power cycle without touching controller registers or GPIO assignments.
bool ftdiUsbOnline(uint8_t slot); // Report one claimed FTDI interface.
bool ftdiUsbSend(uint8_t slot, const uint8_t *data, size_t length); // Submit one bounded bulk OUT transfer.

// Drain bounded protocol callbacks only while the caller owns firmware state.
// Call during USB response waits too; the host task never takes the firmware mutex.
void ftdiUsbServiceCallbacks();

// Snapshot host startup, scheduler, queue, and descriptor evidence without USB I/O.
String ftdiUsbDiagnosticsJson();
