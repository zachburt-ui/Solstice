#pragma once

#include <Arduino.h> // Expose String and the Arduino serial types used by the diagnostics interface.

using SerialDiagnosticsStatusCallback = void (*)(); // Keep the status printer supplied by the firmware state owner.
using SerialDiagnosticsCommandCallback = bool (*)(const String &command); // Keep command routing separate from transport parsing.

// Start the line-oriented recovery monitor on the board's USB serial port.
void beginSerialDiagnostics(SerialDiagnosticsStatusCallback statusCallback,
                            SerialDiagnosticsCommandCallback commandCallback);

// Drain complete lines without blocking the cooperative firmware loop.
void serviceSerialDiagnostics();

// Print bounded, source-backed reset, heap, task, and cooperative-loop data.
void printSerialDiagnosticsSystemStatus();

// Transport-neutral runtime evidence; no command or hardware operation is performed.
String runtimeDiagnosticsJson();
String internalDmaMemoryJson();
String retainedPanicJson();

// Call from the HTTP service task itself; samples its actual core and stack once per second.
void serviceWebTaskDiagnostics();

// Retain one bounded, non-secret commissioning step and optional numeric result.
// The marker records chronology only; it does not identify the cause of a later reset.
void markCommissioningAction(const char *action, int32_t resultCode = 0);
