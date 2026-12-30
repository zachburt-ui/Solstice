/*
 * Waveshare ESP32-S3-POE-ETH-8DI-8RO board-map translation unit.
 * Constants and constexpr validation remain header-visible for existing .ino
 * callers; this file provides a compile-checked implementation boundary.
 */
#include "PinMap.h" // Compile the public board map as a normal C++ module.

static_assert(PinMap::valid(), "Waveshare board map contains an unsafe or duplicate assignment"); // Keep the board-map safety check active in the .cpp build.
