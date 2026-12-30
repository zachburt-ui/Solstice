/*
 * Waveshare ESP32-S3-POE-ETH-8DI-8RO logical I/O and board pin map.
 * Public board-map declarations live here so Arduino .ino modules and normal C++ translation units consume
 * the same fixed Waveshare assignments.
 */
#include <Arduino.h> // Provide fixed-width types for normal C++ compilation.

#ifndef SOLSTICE_PINMAP_INCLUDED
#define SOLSTICE_PINMAP_INCLUDED

namespace PinMap { // Keep the physical board map in one named namespace.
constexpr uint8_t DI1 = 1; // Name logical DI1 as channel one.
constexpr uint8_t DI2 = 2; // Name logical DI2 as channel two.
constexpr uint8_t DI3 = 3; // Name logical DI3 as channel three.
constexpr uint8_t DI4 = 4; // Name logical DI4 as channel four.
constexpr uint8_t DI5 = 5; // Name logical DI5 as channel five.
constexpr uint8_t DI6 = 6; // Name logical DI6 as channel six.
constexpr uint8_t DI7 = 7; // Name logical DI7 as channel seven.
constexpr uint8_t DI8 = 8; // Name logical DI8 as channel eight.
constexpr uint8_t DO1 = 1; // Keep the first logical relay channel explicit.
constexpr uint8_t DO2 = 2; // Keep the second logical relay channel explicit.
constexpr uint8_t DO3 = 3; // Keep the third logical relay channel explicit.
constexpr uint8_t DO4 = 4; // Keep the fourth logical relay channel explicit.
constexpr uint8_t DO5 = 5; // Keep the fifth logical relay channel explicit.
constexpr uint8_t DO6 = 6; // Keep the sixth logical relay channel explicit.
constexpr uint8_t DO7 = 7; // Keep DO7 available as a spare output channel.
constexpr uint8_t DO8 = 8; // Keep DO8 available as a spare output channel.
constexpr uint8_t INVERTER_REMOTE = DO1; // RO1 - inverter remote.
constexpr uint8_t ATS_B_TO_A_TRANSFER_ASSIST = DO2; // RO2 - momentary CENYB B-to-A control-power assist.
constexpr uint8_t AC_CHARGER_SSR_ENABLE = DO3; // RO3 - VEVOR AC charger SSR enable.
constexpr uint8_t CAMPER_DC_MASTER = DO4; // RO4 - Camper DC Loads master.
constexpr uint8_t CABINET_FAN = DO5; // RO5 - cabinet fan.
constexpr uint8_t RENOGY_ENABLE = DO6; // RO6 - vehicle DC-to-DC charger enable.
constexpr uint8_t GENERATOR_START = DO7; // RO7 - generator start/run command.
constexpr uint8_t SPARE_OUTPUT = DO8; // RO8 - spare.
constexpr uint8_t A_AC_PRESENT = DI1; // DI1 - inverter Source A actually producing AC.
constexpr uint8_t B_AC_PRESENT = DI2; // DI2 - external line/generator Source B available.
constexpr uint8_t ATS_POSITION_A = DI3; // DI3 - CENYB physically on Source A.
constexpr uint8_t ATS_POSITION_B = DI4; // DI4 - CENYB physically on Source B.
constexpr uint8_t VEHICLE_POWER_AVAILABLE = DI5; // DI5 - vehicle-side DC-to-DC source available.
constexpr uint8_t GENERATOR_FEEDBACK = DI6; // DI6 - generator run feedback.
constexpr uint8_t SPARE_INPUT_1 = DI7; // DI7 - spare.
constexpr uint8_t SPARE_INPUT_2 = DI8; // DI8 - spare.
constexpr uint8_t TCA9554_ADDRESS = 0x20; // Use the board's fixed seven-bit output-expander address.
constexpr uint8_t I2C_SDA = 42; // Use the board's fixed I2C data pin.
constexpr uint8_t I2C_SCL = 41; // Use the board's fixed I2C clock pin.
constexpr uint8_t W5500_INT = 12; // Use the board's W5500 interrupt pin.
constexpr uint8_t W5500_MOSI = 13; // Use the board's W5500 SPI MOSI pin.
constexpr uint8_t W5500_MISO = 14; // Use the board's W5500 SPI MISO pin.
constexpr uint8_t W5500_SCLK = 15; // Use the board's W5500 SPI clock pin.
constexpr uint8_t W5500_CS = 16; // Use the board's W5500 chip-select pin.
constexpr uint8_t W5500_RST = 39; // Use the board's W5500 reset pin.
/* The Waveshare ESP32-S3-POE-ETH-8DI-8RO TF socket is a one-bit SDMMC
 * connection. Its clock, command, and data pins are separate from the
 * GPIO4-GPIO11 isolated-input bank; using the old SPI map drove DI4/GPIO7. */
constexpr uint8_t SD_MMC_CLK = 48; // Use the board's documented TF clock pin.
constexpr uint8_t SD_MMC_CMD = 47; // Use the board's documented TF command pin.
constexpr uint8_t SD_MMC_D0 = 45; // Use the board's documented one-bit TF data pin.
constexpr uint8_t RS485_TX = 17; // Reserve the board's RS-485 transmit pin.
constexpr uint8_t RS485_RX = 18; // Reserve the board's RS-485 receive pin.
constexpr uint8_t RS485_RTS = 21; // Reserve the board's RS-485 direction pin.
constexpr uint8_t RGB_STATUS_DATA = 38; // Drive the manufacturer's onboard WS2812 status pixel.
constexpr uint8_t CAN_TX = 2; // Reserve the board's CAN transmit pin.
constexpr uint8_t CAN_RX = 3; // Reserve the board's CAN receive pin.
constexpr bool OUTPUT_ACTIVE_HIGH = true; // The TCA9554 output command uses active-high logic.
constexpr bool INPUT_ACTIVE_LOW = true; // The isolated dry-contact inputs are read active-low.
constexpr uint8_t INPUT_CHANNELS[] = {DI1, DI2, DI3, DI4, DI5, DI6, DI7, DI8}; // Keep all logical input channels together.
constexpr uint8_t INPUT_GPIOS[] = {4, 5, 6, 7, 8, 9, 10, 11}; // Keep the board's fixed isolated-input GPIO map together.
constexpr uint8_t OUTPUTS[] = {INVERTER_REMOTE, ATS_B_TO_A_TRANSFER_ASSIST, AC_CHARGER_SSR_ENABLE, CAMPER_DC_MASTER, CABINET_FAN, RENOGY_ENABLE, GENERATOR_START, SPARE_OUTPUT}; // Final low-packed RO1-RO8 map.

constexpr uint8_t inputGpio(uint8_t channel) { // Convert a logical DI channel to its fixed board GPIO.
  return channel >= 1 && channel <= 8 ? INPUT_GPIOS[channel - 1] : 0xFF;
}

constexpr bool valid() { // Check that the board assignments do not duplicate a channel within one bank.
  for (unsigned i = 0; i < sizeof(INPUT_CHANNELS); ++i) { // Check every logical isolated input channel.
    if (INPUT_CHANNELS[i] < 1 || INPUT_CHANNELS[i] > 8) return false; // Reject an input channel outside DI1-DI8.
    if (INPUT_GPIOS[i] < 4 || INPUT_GPIOS[i] > 11) return false; // Reject a GPIO outside the board's isolated-input bank.
    for (unsigned j = i + 1; j < sizeof(INPUT_CHANNELS); ++j) if (INPUT_CHANNELS[i] == INPUT_CHANNELS[j]) return false; // Reject duplicate input channels.
  }
  for (unsigned i = 0; i < sizeof(OUTPUTS); ++i) { // Check every logical TCA9554 output channel.
    if (OUTPUTS[i] < 1 || OUTPUTS[i] > 8) return false; // Reject an output channel outside DO1-DO8.
    for (unsigned j = i + 1; j < sizeof(OUTPUTS); ++j) if (OUTPUTS[i] == OUTPUTS[j]) return false; // Reject duplicate output channels.
  }
  return true; // Report that the board map is internally safe.
}

constexpr uint32_t signature() { // Build a migration signature for this physical map.
  uint32_t hash = 2166136261UL; // Start the FNV-1a hash at its standard offset basis.
  for (uint8_t channel : INPUT_CHANNELS) hash = (hash ^ channel) * 16777619UL; // Include every logical input channel in the signature.
  for (uint8_t gpio : INPUT_GPIOS) hash = (hash ^ gpio) * 16777619UL; // Include every fixed input GPIO in the signature.
  for (uint8_t channel : OUTPUTS) hash = (hash ^ channel) * 16777619UL; // Include every output channel in the signature.
  hash = (hash ^ I2C_SDA) * 16777619UL; // Include the shared I2C data pin in the signature.
  hash = (hash ^ I2C_SCL) * 16777619UL; // Include the shared I2C clock pin in the signature.
  hash = (hash ^ W5500_CS) * 16777619UL; // Include the Ethernet chip-select pin in the signature.
  return hash; // Return the signature used to invalidate stale pin assignments.
}

static_assert(valid(), "Waveshare board map contains an unsafe or duplicate assignment"); // Stop compilation if the board map is invalid.
} // namespace PinMap

#endif // SOLSTICE_PINMAP_INCLUDED
