#pragma once

#include <Arduino.h> // Expose String and fixed-width protocol types.
#include <array> // Keep the shared host-slot protocol table bounded.

struct ControllerState; // The firmware owns the common charger state definition.

struct VeDirectPort { // Keep SmartSolar30 protocol state separate from USB ownership.
  bool attached = false; // Preserve classification while the USB slot is claimed.
  bool isMk3 = false; // Route MK3 binary payloads to the read-only consumer.
  uint8_t slot = 0xFF; // Preserve the shared host slot for response writes.
  String product; // Preserve the USB product descriptor for evidence logs.
  String serial; // Preserve the cable serial descriptor for role identity.
  String line; // Assemble one VE.Direct text line at a time.
  String lastHexResponse; // Preserve the latest HEX response for command readback.
  ControllerState *state = nullptr; // Point at the pinned SmartSolar30 controller state.
  uint32_t lastDataMs = 0; // Keep the last checksum-valid frame timestamp.
  uint8_t frameSum = 0; // Accumulate the complete VE.Direct frame checksum.
  float frameVoltage = NAN; // Keep one direct V field until Checksum commits the frame.
  float frameCurrent = NAN; // Keep one direct I field until Checksum commits the frame.
  float framePanelVoltage = NAN; // Keep one direct VPV field until Checksum commits the frame.
  float framePower = NAN; // Keep one direct PPV field until Checksum commits the frame.
  float frameYieldWh = NAN; // Keep one direct yield field until Checksum commits the frame.
  int frameState = -1; // Keep one direct charger state until Checksum commits the frame.
  int frameError = 0; // Keep one direct error field until Checksum commits the frame.
};

bool mk3UsbTransmitBytes(const uint8_t *data, size_t length); // Send one read-only MK3 inquiry through its pinned FTDI slot.
