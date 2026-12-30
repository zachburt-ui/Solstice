/*
 * Waveshare WS2812 status pixel.
 *
 * The manufacturer places the onboard RGB data line on GPIO38. This module
 * reports controller health and transport availability only; it never changes
 * charger policy or claims that a cable is physically present. The source
 * mapping is complete, while live color output still requires a board check.
 */
#include <Adafruit_NeoPixel.h> // Use the installed WS2812 driver for the onboard pixel.
#include "RGB_Status.h" // Reuse the shared status type before defining RGB behavior.

static Adafruit_NeoPixel rgbStatusPixel(1, PinMap::RGB_STATUS_DATA, NEO_RGB + NEO_KHZ800); // Keep one onboard pixel on the documented data pin.
static RgbStatus rgbStatus = RgbStatus::BOOT; // Start visibly in the boot state until telemetry is evaluated.
static uint32_t nextRgbStatusMs = 0; // Keep pixel updates bounded and cooperative.
static bool rgbStatusPublished = false; // Distinguish the selected state from a frame actually sent to the pixel.
static constexpr uint8_t RGB_STATUS_BRIGHTNESS = 128; // Drive the cabinet indicator at a plainly visible level for commissioning.
static bool rgbDiagnosticOverrideActive = false; // Hold an explicit owner-requested colour until the owner returns the LED to Auto.
static String rgbDiagnosticOverrideName = "auto"; // Expose the exact live diagnostic selection through Wi-Fi diagnostics.
static RgbStatusColor rgbCommandedColor = {0, 0, 0}; // Report the channels actually sent instead of deriving them from automatic state.

static RgbStatusColor rgbColorFor(RgbStatus status) { // Map one health state to a readable status color.
  switch (status) { // Select the color for the current state.
    case RgbStatus::HEALTHY: return {0, 220, 36}; // Green means telemetry and at least one controller are healthy.
    case RgbStatus::DEGRADED: return {255, 120, 0}; // Amber means the system is operating with a stale or unavailable path.
    case RgbStatus::FAULT: return {255, 0, 0}; // Red means a battery/controller fault needs attention.
    case RgbStatus::OFFLINE: return {0, 48, 255}; // Blue means the controller is powered without fresh battery data.
    case RgbStatus::BOOT: default: return {0, 180, 255}; // Blue-cyan marks startup and transport discovery.
  }
}

static RgbStatus evaluateRgbStatus() { // Resolve the aggregate indicator without manufacturing device readings.
  if (!batteryState.jbdFresh()) return RgbStatus::OFFLINE; // Keep missing battery data visibly distinct from a healthy system.
  bool controllerOnline = false; // Track whether at least one direct charger path is current.
  bool controllerFault = false; // Track a reported controller fault separately from a stale path.
  for (size_t index = 0; index < controllerCount; ++index) { // Inspect only the installed controller records.
    controllerOnline = controllerOnline || controllers[index].controlOnline; // Count direct transport evidence only.
    controllerFault = controllerFault || controllers[index].health == DeviceHealth::FAULTED; // Preserve a fault indication.
  }
  if (controllerFault || batteryState.protectionFlags) return RgbStatus::FAULT; // Red is reserved for explicit protection/fault evidence.
  return controllerOnline ? RgbStatus::HEALTHY : RgbStatus::DEGRADED; // Amber means telemetry exists but a direct path is still unavailable.
}

static void publishRgbColor(const RgbStatusColor &color) { // Send one explicit channel triplet and retain the exact diagnostic evidence.
  rgbCommandedColor = color; // Preserve the unscaled command before the NeoPixel brightness setting is applied.
  rgbStatusPixel.setPixelColor(0, rgbStatusPixel.Color(color.red, color.green, color.blue)); // Set the one onboard pixel.
  rgbStatusPixel.show(); // Commit the color to the LED.
  rgbStatusPublished = true; // Record that the selected frame was sent on GPIO38.
}

bool setRgbDiagnosticOverride(const String &requestedColor, String &message) { // Select a live commissioning colour without changing health policy.
  String colorName = requestedColor; // Keep the caller's String separate while normalizing the command.
  colorName.trim();
  colorName.toLowerCase();
  if (colorName == "auto") {
    rgbDiagnosticOverrideActive = false;
    rgbDiagnosticOverrideName = "auto";
    rgbStatusPublished = false; // Force the next service pass to restore the measured automatic state.
    nextRgbStatusMs = millis();
    message = "RGB status returned to automatic control";
    return true;
  }
  RgbStatusColor color{};
  if (colorName == "red") color = {255, 0, 0};
  else if (colorName == "green") color = {0, 255, 0};
  else if (colorName == "blue") color = {0, 0, 255};
  else if (colorName == "off") color = {0, 0, 0};
  else { message = "RGB colour must be red, green, blue, off, or auto"; return false; }
  rgbDiagnosticOverrideActive = true;
  rgbDiagnosticOverrideName = colorName;
  publishRgbColor(color);
  message = String("RGB diagnostic colour commanded: ") + colorName;
  return true;
}

void beginRgbStatus() { // Initialize the onboard pixel without blocking startup.
  rgbStatusPixel.begin(); // Enable the WS2812 data driver.
  rgbStatusPixel.setBrightness(RGB_STATUS_BRIGHTNESS); // Use a visible commissioning level without driving the pixel at full power.
  rgbStatusPixel.clear(); // Start from a known off state.
  rgbStatusPixel.show(); // Commit the off state before evaluating telemetry.
  rgbStatusPublished = false; // Force the first service pass to send BOOT even though BOOT is already selected.
  nextRgbStatusMs = millis(); // Allow the first service call to publish BOOT.
}

void serviceRgbStatus() { // Refresh the aggregate status at a bounded cadence.
  if (rgbDiagnosticOverrideActive) return; // Preserve the explicit commissioning colour until an Auto command restores status control.
  if (static_cast<int32_t>(millis() - nextRgbStatusMs) < 0) return; // Keep pixel updates cooperative.
  nextRgbStatusMs = millis() + 250UL; // Limit status updates to four per second.
  const uint32_t now = millis(); // Use one timestamp for the complete startup self-test decision.
  RgbStatus next; // Select either one startup-test color or the current measured status.
  if (now < 1000UL) next = RgbStatus::BOOT; // Show cyan first to prove the blue and green channels.
  else if (now < 2000UL) next = RgbStatus::HEALTHY; // Show green for one second.
  else if (now < 3000UL) next = RgbStatus::DEGRADED; // Show amber for one second.
  else if (now < 4000UL) next = RgbStatus::FAULT; // Show red for one second.
  else if (now < 5000UL) next = RgbStatus::OFFLINE; // Show blue for one second.
  else next = evaluateRgbStatus(); // Return to the measured controller status after the visible self-test.
  if (next == rgbStatus && rgbStatusPublished) return; // Avoid retransmission only after this state has actually been sent.
  rgbStatus = next; // Publish the new state internally.
  publishRgbColor(rgbColorFor(rgbStatus)); // Send and retain the exact automatic status colour.
}

const char *rgbStatusText() { // Return a stable API/UI status name.
  switch (rgbStatus) { // Select the public status label.
    case RgbStatus::HEALTHY: return "healthy";
    case RgbStatus::DEGRADED: return "degraded";
    case RgbStatus::FAULT: return "fault";
    case RgbStatus::OFFLINE: return "offline";
    case RgbStatus::BOOT: default: return "boot";
  }
}

String rgbStatusJson() { // Report the commanded pixel state without claiming optical feedback.
  return String("{\"state\":\"") + rgbStatusText() + "\",\"frame_sent\":" + (rgbStatusPublished ? "true" : "false") +
      ",\"data_gpio\":" + PinMap::RGB_STATUS_DATA + ",\"brightness\":" + RGB_STATUS_BRIGHTNESS +
      ",\"diagnostic_override\":" + (rgbDiagnosticOverrideActive ? "true" : "false") +
      ",\"diagnostic_colour\":\"" + rgbDiagnosticOverrideName + "\"" +
      ",\"commanded\":{\"red\":" + rgbCommandedColor.red + ",\"green\":" + rgbCommandedColor.green + ",\"blue\":" + rgbCommandedColor.blue + "}}";
}
