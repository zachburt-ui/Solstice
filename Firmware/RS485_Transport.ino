/*
 * Waveshare board RS485 transport foundation.
 *
 * The commissioned UART pins are GPIO17 TX, GPIO18 RX, and GPIO21 RTS. RTS
 * drives the external transceiver direction: LOW receives, HIGH transmits.
 * This module is transport-neutral so a future Modbus RTU device can share the
 * framing boundary without coupling the UI or charge policy to a UART. The
 * configured PZEM-016 uses the board bus at 9600 8N1.
 *
 * Initialization is nonblocking and does not send a device command. Callers
 * must explicitly provide a complete frame to rs485WriteFrame().
 */

#include <driver/uart.h>

static constexpr int8_t SOLSTICE_RS485_TX_PIN = 17;
static constexpr int8_t SOLSTICE_RS485_RX_PIN = 18;
static constexpr int8_t SOLSTICE_RS485_RTS_PIN = 21;
static constexpr uint32_t SOLSTICE_RS485_BAUD = 9600UL;
static constexpr uint32_t SOLSTICE_RS485_CONFIG = SERIAL_8N1;
static constexpr size_t SOLSTICE_RS485_RX_BUFFER_SIZE = 256;

static HardwareSerial solsticeRs485Serial(1);
static uint8_t solsticeRs485RxBuffer[SOLSTICE_RS485_RX_BUFFER_SIZE] = {};
static size_t solsticeRs485RxLength = 0;
static bool solsticeRs485Ready = false;
static uint32_t solsticeRs485Config = SOLSTICE_RS485_CONFIG;
static uint32_t solsticeRs485LastByteMs = 0;

void beginRs485Transport() {
  pinMode(SOLSTICE_RS485_RTS_PIN, OUTPUT);
  digitalWrite(SOLSTICE_RS485_RTS_PIN, LOW); // Receive mode is the safe idle state.
  solsticeRs485Serial.begin(SOLSTICE_RS485_BAUD, SOLSTICE_RS485_CONFIG,
                            SOLSTICE_RS485_RX_PIN, SOLSTICE_RS485_TX_PIN);
  solsticeRs485Serial.setTimeout(0); // Keep all reads nonblocking for the main loop.
  solsticeRs485RxLength = 0;
  solsticeRs485Config = SOLSTICE_RS485_CONFIG;
  solsticeRs485Ready = true;
  solsticeRs485LastByteMs = millis();
}

// The single protocol scheduler selects framing only between transactions.
// Preserve the commissioned PZEM-016 8N1 path when no DC meter is configured.
bool rs485SelectFraming(uint32_t config) {
  if (!solsticeRs485Ready || (config != SERIAL_8N1 && config != SERIAL_8N2)) return false;
  if (config == solsticeRs485Config) return true;
  if (solsticeRs485RxLength || solsticeRs485Serial.available()) return false;
  // Preserve the Arduino driver's RX queue, callbacks and pin ownership.
  // HardwareSerial.end()/begin() disrupted replies when alternating meters.
  if (uart_wait_tx_done(UART_NUM_1, 0) != ESP_OK) return false;
  if (uart_set_stop_bits(UART_NUM_1, config == SERIAL_8N2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1) != ESP_OK) return false;
  solsticeRs485Config = config;
  return true;
}

void serviceRs485Transport() {
  if (!solsticeRs485Ready) return;
  while (solsticeRs485Serial.available()) {
    const int received = solsticeRs485Serial.read();
    if (received < 0) break;
    solsticeRs485LastByteMs = millis();
    if (solsticeRs485RxLength < sizeof(solsticeRs485RxBuffer)) {
      solsticeRs485RxBuffer[solsticeRs485RxLength++] = static_cast<uint8_t>(received);
    } else {
      // Drop an overlong partial frame so the next caller starts at a boundary.
      solsticeRs485RxLength = 0;
    }
  }
}

bool rs485TransportReady() {
  return solsticeRs485Ready;
}

size_t rs485AvailableBytes() {
  return solsticeRs485RxLength;
}

uint32_t rs485LastByteMs() {
  return solsticeRs485LastByteMs;
}

bool rs485ReadFrame(uint8_t *frame, size_t capacity, size_t &length) {
  if (frame && capacity && solsticeRs485RxLength > capacity) solsticeRs485RxLength = 0; // Discard the entire oversized reply before the next poll.
  if (!frame || !capacity || !solsticeRs485RxLength) {
    length = 0;
    return false;
  }
  memcpy(frame, solsticeRs485RxBuffer, solsticeRs485RxLength);
  length = solsticeRs485RxLength;
  solsticeRs485RxLength = 0;
  return length > 0;
}

bool rs485WriteFrame(const uint8_t *frame, size_t length) {
  if (!solsticeRs485Ready || !frame || !length) return false;
  digitalWrite(SOLSTICE_RS485_RTS_PIN, HIGH); // Select transmit direction before the first byte.
  const size_t written = solsticeRs485Serial.write(frame, length);
  solsticeRs485Serial.flush(); // Wait for the UART shift register before releasing the bus.
  digitalWrite(SOLSTICE_RS485_RTS_PIN, LOW); // Return to receive mode for the response.
  return written == length;
}
