/*
 * Synchronous Modbus TCP transport for native and bridged Ethernet devices.
 *
 * Addresses passed here are zero-based PDU addresses, not one-based register
 * labels from manuals. Every response must match its MBAP transaction ID,
 * protocol ID, unit, function, and declared byte count; exceptions, timeouts,
 * short frames, and socket loss fail the caller without fabricating values.
 * Device-specific code remains responsible for engineering scaling, safety,
 * write readback, retry cadence, and event logging.
 */
#include <NetworkClient.h> // Bring in NetworkClient.h so this file can use its declarations.

static uint16_t modbusTransaction = 1; // Retain the next protocol transaction identity under the Modbus owner.
static SemaphoreHandle_t modbusTcpOwner = nullptr; // Serialize detached polls and state-owned command/readback transactions.
static std::atomic<uint32_t> modbusControlPending{0}; // Count control transactions so concurrent callers cannot clear one another's priority.
bool morningstarControlWaiting() { return modbusControlPending.load(std::memory_order_acquire) != 0; } // Read the control-priority count without taking the state lock.
bool prepareModbusTcpOwner() { // Allocate the shared owner before starting any detached reader.
  if (!modbusTcpOwner) modbusTcpOwner = xSemaphoreCreateRecursiveMutex(); // Use recursive ownership for a command followed by its readback.
  return modbusTcpOwner != nullptr; // A failed allocation must keep all calls on the existing synchronous path.
}
struct ModbusTcpOwnerGuard { // Hold one complete exchange or command sequence without exposing a shared socket.
  bool held = false; // Distinguish actual mutex ownership from the synchronous fallback.
  bool available = true; // Permit the original synchronous path when no detached worker can run.
  bool priority = false; // Keep telemetry from starting a follow-up read throughout a control transaction.
  explicit ModbusTcpOwnerGuard(bool required = true, bool control = false, uint32_t waitMs = 20000) { // Allow a bounded wait for the current socket operation, including the Arduino client write-retry window.
    priority = required && control; if (priority) modbusControlPending.fetch_add(1, std::memory_order_acq_rel); // Give control priority before and during its transaction.
    if (required && modbusTcpOwner) { held = xSemaphoreTakeRecursive(modbusTcpOwner, pdMS_TO_TICKS(waitMs)) == pdTRUE; available = held; } // Do not enter the transport after a failed owner acquisition.
    if (priority && !available) { modbusControlPending.fetch_sub(1, std::memory_order_acq_rel); priority = false; } // Release only this caller's priority if ownership could not be acquired.
  }
  ~ModbusTcpOwnerGuard() { if (held) xSemaphoreGiveRecursive(modbusTcpOwner); if (priority) modbusControlPending.fetch_sub(1, std::memory_order_acq_rel); } // Release transport before retiring this caller's priority.
  explicit operator bool() const { return available; } // Let callers report a busy owner rather than fabricating a response.
};

struct ModbusCommandConnection { // Share a socket only within one externally serialized ProStar operation.
  NetworkClient client; String peer; uint16_t port=0; bool enabled=false, requestedOn=false, triStar=false; // Bind reuse to this exact target and command.
  uint32_t started=0, ownerWaitUs=0, opens=0, reuses=0, exchanges=0; // Attribute physical connection costs to a real command.
  static ModbusCommandConnection *active; // Access only after the recursive Modbus owner has been acquired.
  struct Timing { uint32_t durationUs=0, ownerWaitUs=0, opens=0, reuses=0, exchanges=0, count=0, passes=0; }; // Keep separate last stop and start measurements.
  bool (*submitWrite)(NetworkClient &,const uint8_t *,size_t)=nullptr; // Let current automation send its prepared frame while the worker handles all socket waits.
  uint32_t firstPass=completedControlPasses.load(std::memory_order_relaxed); // Count actual main-loop progress across this command.
  static portMUX_TYPE timingLock; // Protect the small diagnostic copy across both cores.
  static Timing last[4]; // Read diagnostics while the main state owner excludes charger commands.
  ModbusCommandConnection(bool ethernet,bool on,uint32_t since) : enabled(ethernet), requestedOn(on) { if (enabled) { started=since; ownerWaitUs=micros()-since; active=this; } }
  ~ModbusCommandConnection() { // Close the connection even when a caller exits early after a failed readback.
    if (enabled) { client.stop(); active=nullptr; if (exchanges) { portENTER_CRITICAL(&timingLock); Timing &t=last[(triStar?2:0)+(requestedOn?1:0)]; t.durationUs=micros()-started; t.ownerWaitUs=ownerWaitUs; t.opens=opens; t.reuses=reuses; t.exchanges=exchanges; ++t.count; t.passes=completedControlPasses.load(std::memory_order_relaxed)-firstPass; portEXIT_CRITICAL(&timingLock); } } // Never carry a socket across registry changes or command boundaries.
  }
};
ModbusCommandConnection *ModbusCommandConnection::active=nullptr; // Ordinary polls keep their independent connections.
portMUX_TYPE ModbusCommandConnection::timingLock=portMUX_INITIALIZER_UNLOCKED; // Serialize diagnostic snapshots without taking the socket mutex.
ModbusCommandConnection::Timing ModbusCommandConnection::last[4]; // Command readbacks remain independent of this timing record.
String morningstarCommandTimingJson(bool triStar) { // Publish separate start and stop observations without doing transport work.
  String out="{"; for (unsigned i=0;i<2;++i) { portENTER_CRITICAL(&ModbusCommandConnection::timingLock); const auto t=ModbusCommandConnection::last[(triStar?2:0)+i]; portEXIT_CRITICAL(&ModbusCommandConnection::timingLock); // Read the last completed operation of each direction.
    out+=i ? ",\"start\":{" : "\"stop\":{"; out+=String("\"count\":")+t.count+",\"duration_us\":"+t.durationUs+",\"owner_wait_us\":"+t.ownerWaitUs+",\"connections_opened\":"+t.opens+",\"connections_reused\":"+t.reuses+",\"exchanges\":"+t.exchanges+",\"control_passes_during_command\":"+t.passes+"}"; // Include successes and failed readbacks in measured transport work.
  } return out+"}";
}
static bool readModbusBytes(NetworkClient &client,uint8_t *out,size_t need,uint32_t deadline) { // Read a fragmented header or body against the same absolute response deadline.
  size_t got=0; while (got<need && static_cast<int32_t>(deadline-millis())>0) { // Bound all fragments together, including time already spent waiting for the header.
    const int available=client.available(); // A TCP FIN may follow buffered data.
    if (available>0) { const int n=client.read(out+got,min(need-got,static_cast<size_t>(available))); if (n>0) { got+=static_cast<size_t>(n); continue; } } // Consume only received bytes without starting a second Stream timeout.
    if (!client.connected()) break; delay(1); // Yield until more bytes arrive or the connection closes.
  } return got==need; // An incomplete response has no measurement or control meaning.
}
static bool modbusExchange(const char *host,uint16_t port,uint8_t unit,const uint8_t *pdu,size_t pduLength,uint8_t *response,size_t responseCapacity,size_t &responseLength,String &error) { // Perform one validated request and keep unit and function ownership at the protocol boundary.
  responseLength=0; if (!pduLength || pduLength>253) { error="invalid Modbus request length"; return false; } // Reject invalid requests before opening or writing a socket.
  ModbusTcpOwnerGuard owner; if (!owner) { error="Modbus TCP transport is busy"; return false; } // Serialize standalone polls with complete charger commands.
  NetworkClient separate; auto *scope=ModbusCommandConnection::active; NetworkClient &client=scope?scope->client:separate; // Use an exclusive command socket or the established single-request behavior.
  bool reused=scope && scope->peer==host && scope->port==port && client.connected(); // Never reuse a stream across different hosts or ports.
  if (scope) { ++scope->exchanges; if (reused) ++scope->reuses; } // Count logical protocol transactions independently of TCP reconnects.
  for (;;) { // A stale reused connection may be retried once for a read-only function.
    if (!reused) { client.stop(); client.setTimeout(1200); if (scope) { scope->peer=host; scope->port=port; ++scope->opens; } // Reset all old RX bytes on a new connection.
      if (!client.connect(host,port,1200)) { error=String("connect failed: ")+host+':'+port; return false; } // Preserve the original connect deadline.
    }
    const uint16_t transaction=modbusTransaction++; // Give every wire attempt a new transaction ID.
    uint8_t request[260]={static_cast<uint8_t>(transaction>>8),static_cast<uint8_t>(transaction),0,0,static_cast<uint8_t>((pduLength+1)>>8),static_cast<uint8_t>(pduLength+1),unit}; // Build the MBAP header.
    memcpy(request+7,pdu,pduLength); // Keep the complete PDU in the same TCP write.
    const bool sent=(scope && scope->submitWrite && pdu[0]==5) ? scope->submitWrite(client,request,7+pduLength) : client.write(request,7+pduLength)==7+pduLength; uint8_t header[7]; const uint32_t deadline=millis()+1300U; // Start one deadline after submitting the full frame.
    if (sent && readModbusBytes(client,header,sizeof(header),deadline)) { // A complete header is mandatory before interpreting returned length.
      const uint16_t tx=(header[0]<<8)|header[1],length=(header[4]<<8)|header[5]; // Decode the server's claimed identity and payload size.
      if (tx!=transaction || header[2] || header[3] || header[6]!=unit || length<2 || static_cast<size_t>(length-1)>responseCapacity) { client.stop(); error="invalid Modbus TCP header"; return false; } // Reject mismatched or oversized messages without reusing the stream.
      if (!readModbusBytes(client,response,length-1,deadline)) { client.stop(); error="Modbus response body timeout"; return false; } // The header wait has already consumed part of this deadline.
      if (response[0]==(pdu[0]|0x80U)) { error=String("Modbus exception ")+(length>2?response[1]:0); client.stop(); return false; } // Report the device exception distinctly.
      if (response[0]!=pdu[0]) { client.stop(); error="invalid Modbus response function"; return false; } // Prevent accepting another operation's reply.
      responseLength=length-1; if (!scope) client.stop(); return true; // Keep a successful command connection only until the enclosing operation ends.
    } // Handle a closed or incomplete stream before a valid header.
    const bool closed=!client.connected(); client.stop(); // Never reuse a damaged or ambiguous stream.
    if (reused && closed && (pdu[0]==1 || pdu[0]==3)) { reused=false; continue; } // Only a pure coil/register read on a previously live socket can be replayed.
    error=sent ? "Modbus response header timeout" : "short Modbus TCP write"; return false; // Never automatically replay a write, including one with a lost echo.
  }
}

static bool decodeModbusProductCode(const uint8_t *reply, size_t length, String &productCode, String &error) {
  if (length < 7 || reply[0] != 0x2b || reply[1] != 0x0e || reply[2] != 1) {
    error = "Invalid Modbus device identification response";
    return false;
  }
  size_t offset = 7;
  for (uint8_t object = 0; object < reply[6]; ++object) {
    if (length - offset < 2) break;
    const uint8_t id = reply[offset++];
    const uint8_t size = reply[offset++];
    if (size > length - offset) break;
    if (id == 1 && size != 0) {
      productCode = String(reinterpret_cast<const char *>(reply + offset), size);
      return true;
    }
    offset += size;
  }
  error = "Modbus product code unavailable";
  return false;
}

bool modbusReadProductCode(const char *host, uint16_t port, uint8_t unit, String &productCode, String &error) {
  const uint8_t request[] = {0x2B, 0x0E, 0x01, 0x00};
  uint8_t reply[253];
  size_t length = 0;
  return modbusExchange(host, port, unit, request, sizeof(request), reply, sizeof(reply), length, error) &&
      decodeModbusProductCode(reply, length, productCode, error);
}

bool modbusReadHolding(const char *host, uint16_t port, uint8_t unit, uint16_t address,
                       uint16_t count, uint16_t *output, String &error) {
  if (!count || count > 100) { error = "invalid holding-register count"; return false; }
  const uint8_t pdu[] = {3, static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                         static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count)};
  uint8_t response[205]; size_t length = 0;
  if (!modbusExchange(host, port, unit, pdu, sizeof(pdu), response, sizeof(response), length, error)) return false;
  if (length != static_cast<size_t>(2 + count * 2) || response[0] != 3 || response[1] != count * 2) {
    error = "invalid holding-register response"; return false;
  }
  for (uint16_t index = 0; index < count; ++index) output[index] = (response[2 + index * 2] << 8) | response[3 + index * 2];
  return true;
}

/* FC1/FC2 share packed least-significant-bit-first decoding. The response byte
 * count is checked before any requested coil/discrete input is unpacked. */
static bool modbusReadBits(const char *host, uint16_t port, uint8_t unit, uint8_t functionCode,
                           uint16_t address, uint16_t count, bool *output, String &error) {
  if (!count || count > 64) { error = "invalid bit count"; return false; }
  const uint8_t pdu[] = {functionCode, static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                         static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count)};
  uint8_t response[16]; size_t length = 0;
  if (!modbusExchange(host, port, unit, pdu, sizeof(pdu), response, sizeof(response), length, error)) return false;
  const uint8_t bytes = (count + 7) / 8;
  if (length != static_cast<size_t>(2 + bytes) || response[0] != functionCode || response[1] != bytes) {
    error = functionCode == 1 ? "invalid coil response" : "invalid discrete-input response"; return false;
  }
  for (uint16_t index = 0; index < count; ++index) output[index] = response[2 + index / 8] & (1U << (index & 7));
  return true;
}

bool modbusReadCoils(const char *host, uint16_t port, uint8_t unit, uint16_t address,
                     uint16_t count, bool *output, String &error) {
  return modbusReadBits(host, port, unit, 1, address, count, output, error);
}

bool modbusReadDiscreteInputs(const char *host, uint16_t port, uint8_t unit, uint16_t address,
                              uint16_t count, bool *output, String &error) {
  return modbusReadBits(host, port, unit, 2, address, count, output, error);
}

/* FC5/FC6 must echo address and value. Safety-relevant callers additionally
 * perform a physical state/register readback after this protocol echo. */
static bool modbusWriteAndEcho(const char *host, uint16_t port, uint8_t unit, const uint8_t *pdu,
                               size_t pduLength, String &error, uint16_t *echoAddress, uint16_t *echoValue) { // Record a returned single-coil echo without weakening validation.
  uint8_t response[8]; size_t length = 0;
  if (!modbusExchange(host, port, unit, pdu, pduLength, response, sizeof(response), length, error)) return false;
  if (echoAddress && echoValue && length>=5U && response[0]==0x05) { // Decode only a real single-coil reply including mismatched address or value.
    *echoAddress=static_cast<uint16_t>(response[1]<<8)|response[2]; // Preserve the actual PDU address.
    *echoValue=static_cast<uint16_t>(response[3]<<8)|response[4]; // Preserve the exact wire value before comparing it.
  } // Continue with the normal strict echo validation.
  if (length != pduLength || memcmp(response, pdu, pduLength)) { error = "Modbus write echo mismatch"; return false; }
  return true;
}

bool modbusWriteRegister(const char *host, uint16_t port, uint8_t unit, uint16_t address,
                         uint16_t value, String &error) {
  const uint8_t pdu[] = {6, static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                         static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
  return modbusWriteAndEcho(host, port, unit, pdu, sizeof(pdu), error, nullptr, nullptr); // Register writes have no coil observation.
}

bool modbusWriteCoilObserved(const char *host, uint16_t port, uint8_t unit, uint16_t address, // Retain the independent charge-disconnect read.
                             bool value, uint16_t &echoAddress, uint16_t &echoValue, String &error) { // Capture the observed acknowledgement separately from the command.
  echoAddress=UINT16_MAX; echoValue=0; // Mark the echo absent until a complete FC05 response is received.
  const uint16_t raw = value ? 0xFF00 : 0x0000;
  const uint8_t pdu[] = {5, static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
                         static_cast<uint8_t>(raw >> 8), static_cast<uint8_t>(raw)};
  return modbusWriteAndEcho(host,port,unit,pdu,sizeof(pdu),error,&echoAddress,&echoValue); // Use one validator for register and coil echoes.
}
bool modbusWriteCoil(const char *host, uint16_t port, uint8_t unit, uint16_t address,
                     bool value, String &error) {
  uint16_t echoAddress=0, echoValue=0; // Capture the observed acknowledgement separately from the command.
  return modbusWriteCoilObserved(host, port, unit, address, value, echoAddress, echoValue, error); // Capture the observed acknowledgement separately from the command.
}
