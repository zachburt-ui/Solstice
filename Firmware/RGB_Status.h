#pragma once

#include <Arduino.h> // Provide the fixed-width type used by the shared RGB status enum.

enum class RgbStatus : uint8_t { BOOT, HEALTHY, DEGRADED, FAULT, OFFLINE }; // Keep the visible RGB health vocabulary shared across translation units.

struct RgbStatusColor { // Retain the unscaled commanded channels for wireless diagnostics.
  uint8_t red;
  uint8_t green;
  uint8_t blue;
};

bool setRgbDiagnosticOverride(const String &requestedColor, String &message); // Select one explicit commissioning colour or return to automatic status.
