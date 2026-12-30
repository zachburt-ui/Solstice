/*
 * Compatibility wrapper for the existing Arduino sketch file name.
 * The public board map is implemented by PinMap.h/PinMap.cpp; keeping this
 * .ino file preserves the current firmware folder and Arduino source layout.
 */
#include "PinMap.h" // Keep legacy .ino inclusion bound to the shared header.
