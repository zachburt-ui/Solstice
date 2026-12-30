#include "Serial_Diagnostics.h" // Use the narrow serial diagnostics interface.

#include <esp_system.h> // Expose the reset reason supplied by the ESP32 core.
#include <esp_app_desc.h>
#include <esp32-hal.h>
#include <esp_heap_caps.h> // Keep ordinary buffers in available external RAM and capture failed allocations.
#include <esp_debug_helpers.h>
#include <esp_cpu_utils.h>
#include <esp_attr.h> // Expose RTC_NOINIT_ATTR for reset-surviving diagnostics evidence.
#include <freertos/FreeRTOS.h> // Expose scheduler types used by diagnostics.
#include <stddef.h> // Locate the checksum boundary without depending on structure padding.
#include <string.h> // Copy bounded fixed-size retained records.
#include <freertos/task.h> // Expose the bounded scheduler task-count query.
#include <freertos/idf_additions.h> // Read the SDK's stable per-core idle counters without enumerating task names.

namespace {
constexpr size_t SERIAL_COMMAND_CAPACITY = 400; // Also fit one bounded 127-byte JBD console frame as spaced hex.
char serialCommand[SERIAL_COMMAND_CAPACITY] = {}; // Keep the current monitor line in one fixed buffer.
size_t serialCommandLength = 0; // Track the number of buffered bytes without allocating per character.
SerialDiagnosticsStatusCallback statusCallback = nullptr; // Keep the firmware-owned status printer.
SerialDiagnosticsCommandCallback commandCallback = nullptr; // Keep the firmware-owned command router.
bool serialWatchEnabled = false; // Keep optional periodic output disabled unless requested by the debugger.
uint32_t serialDiagnosticsStartedMs = 0; // Measure current application runtime.
uint32_t serialDiagnosticsLastWatchMs = 0; // Bound optional watch output cadence.
uint32_t serialDiagnosticsLastHeartbeatMs = 0; // Track the latest cooperative-loop pass.
uint32_t serialDiagnosticsLoopCount = 0; // Count monitor service passes as a liveness signal.
constexpr uint32_t SERIAL_DIAGNOSTICS_RTC_MAGIC = 0x534F4C54UL; // Version this retained layout; reject the former five-word record.
constexpr uint32_t SERIAL_LIVENESS_REPORT_MS = 5000; // Keep optional watch output bounded.
constexpr uint32_t SERIAL_HEARTBEAT_SAVE_MS = 1000; // Retain a coarse heartbeat without flash writes.

// Each task samples itself rather than inspecting another task's changing handle.
struct RuntimeTaskSample {
  uint32_t seen;
  uint32_t sampledMs;
  int32_t core;
  uint32_t stackHighWaterBytes;
};

struct SerialDiagnosticsRetainedState {
  uint32_t magic;
  uint32_t bootCount;
  uint32_t resetReason;
  uint32_t previousUptimeMs;
  uint32_t previousLoopCount;
  uint32_t previousHeartbeatMs;
  RuntimeTaskSample controlTask;
  RuntimeTaskSample webTask;
  uint32_t heapFreeBytes;
  uint32_t heapMinimumBytes;
  uint32_t heapLargestBytes;
  uint32_t psramFreeBytes;
  uint32_t heapSampledMs;
  uint32_t actionPresent;
  uint32_t actionAtMs;
  int32_t actionResultCode;
  char action[64];
  uint32_t checksum;
};

// RTC storage is not flash storage. A power loss, incompatible image, or torn
// update can invalidate it; validity never implies a diagnosis of reset cause.
RTC_NOINIT_ATTR SerialDiagnosticsRetainedState retainedState;
constexpr uint32_t PANIC_RECORD_MAGIC = 0x53504632; // Distinguish the expanded RTC layout from older records.
constexpr size_t PANIC_FRAME_LIMIT = 60; // Keep the SDK backtrace through the DNS caller when available.
struct PanicRecord {
  uint32_t magic, core, pc, frames, truncated, corrupt; // Retain bounded numeric exception metadata.
  uint32_t reasonAddress; // Decode static SDK panic reasons with the matching ELF after restart.
  uint32_t addresses[PANIC_FRAME_LIMIT];
  uint8_t image[32];
};
RTC_NOINIT_ATTR volatile PanicRecord retainedPanic;
static uint8_t runningPanicImage[32];

static void IRAM_ATTR capturePanic(arduino_panic_info_t *info, void *) {
  if (!info) return;
  retainedPanic.magic = 0;
  const unsigned count = info->backtrace_len > PANIC_FRAME_LIMIT ? PANIC_FRAME_LIMIT : info->backtrace_len;
  retainedPanic.core = info->core;
  retainedPanic.pc = reinterpret_cast<uintptr_t>(info->pc); // Preserve the exception address when the SDK reports one.
  retainedPanic.reasonAddress = reinterpret_cast<uintptr_t>(info->reason); // Avoid dereferencing flash or an invalid pointer in the panic handler.
  retainedPanic.frames = count;
  retainedPanic.truncated = info->backtrace_continues || info->backtrace_len > count;
  retainedPanic.corrupt = info->backtrace_corrupt;
  for (unsigned i = 0; i < count; ++i) retainedPanic.addresses[i] = info->backtrace[i];
  for (unsigned i = 0; i < sizeof(runningPanicImage); ++i) retainedPanic.image[i] = runningPanicImage[i];
  retainedPanic.magic = PANIC_RECORD_MAGIC;
}
SerialDiagnosticsRetainedState priorBootState{};
bool priorBootValid = false;
bool diagnosticsInitialized = false;
portMUX_TYPE diagnosticsMux = portMUX_INITIALIZER_UNLOCKED;

// A separate bounded record survives a warm reset without changing the existing
// liveness layout. The allocator callback does not allocate, log, write flash or wait.
struct AllocationFailureRecord { uint32_t magic, count, bytes, caps, atMs, check; };
constexpr uint32_t ALLOCATION_FAILURE_MAGIC = 0x53414631;
RTC_NOINIT_ATTR AllocationFailureRecord retainedAllocationFailure;
AllocationFailureRecord priorAllocationFailure{};
struct PacketDmaFailure {
  uint32_t bytes = 0, atMs = 0;
  char task[configMAX_TASK_NAME_LEN] = {};
  uint8_t depth = 0;
  uint32_t addresses[12] = {};
};
struct AllocationFailureOrigin {
  uint32_t internalDmaFailures = 0;
  int core = -1;
  bool interrupt = false;
  char task[configMAX_TASK_NAME_LEN] = {};
  PacketDmaFailure firstPacket;
};
AllocationFailureOrigin allocationFailureOrigin{};
static uint32_t allocationCallbackBusy = 0;
static uint32_t generalAllocationInternalLimit = 4096;
static bool allocationHookRegistered = false;
static uint32_t allocationFailureCheck(const AllocationFailureRecord &r) {
  return r.count ^ r.bytes ^ r.caps ^ r.atMs ^ ALLOCATION_FAILURE_MAGIC;
}
static void captureAllocationFailure(size_t bytes, uint32_t caps, const char *) {
  // A concurrent failure may be omitted; never delay the failing allocator.
  if (__atomic_exchange_n(&allocationCallbackBusy, 1U, __ATOMIC_ACQUIRE)) return;
  retainedAllocationFailure.magic = 0;
  ++retainedAllocationFailure.count;
  retainedAllocationFailure.bytes = bytes;
  retainedAllocationFailure.caps = caps;
  retainedAllocationFailure.atMs = millis();
  constexpr uint32_t internalDma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
  if ((caps & internalDma) == internalDma) ++allocationFailureOrigin.internalDmaFailures;
  allocationFailureOrigin.core = xPortGetCoreID();
  allocationFailureOrigin.interrupt = xPortInIsrContext();
  allocationFailureOrigin.task[0] = '\0';
  if (!allocationFailureOrigin.interrupt) {
    if (TaskHandle_t task = xTaskGetCurrentTaskHandle()) {
      const char *name = pcTaskGetName(task);
      size_t i = 0;
      for (; i + 1 < sizeof(allocationFailureOrigin.task) && name[i]; ++i) allocationFailureOrigin.task[i] = name[i];
      allocationFailureOrigin.task[i] = '\0';
    }
    PacketDmaFailure &first = allocationFailureOrigin.firstPacket;
    if (!first.bytes && (caps & internalDma) == internalDma && bytes >= 1200 && bytes <= 1700) {
      first.bytes = bytes;
      first.atMs = retainedAllocationFailure.atMs;
      memcpy(first.task, allocationFailureOrigin.task, sizeof(first.task));
      esp_backtrace_frame_t frame{};
      esp_backtrace_get_start(&frame.pc, &frame.sp, &frame.next_pc);
      while (frame.pc && first.depth < sizeof(first.addresses) / sizeof(first.addresses[0])) {
        first.addresses[first.depth++] = esp_cpu_process_stack_pc(frame.pc);
        if (!frame.next_pc || !esp_backtrace_get_next_frame(&frame)) break;
      }
    }
  }
  retainedAllocationFailure.check = allocationFailureCheck(retainedAllocationFailure);
  __atomic_store_n(&retainedAllocationFailure.magic, ALLOCATION_FAILURE_MAGIC, __ATOMIC_RELEASE);
  __atomic_store_n(&allocationCallbackBusy, 0U, __ATOMIC_RELEASE);
}
static String allocationFailureJson(const AllocationFailureRecord &r) {
  if (r.magic != ALLOCATION_FAILURE_MAGIC || r.check != allocationFailureCheck(r)) return "null";
  return String("{\"observed_count\":") + r.count + ",\"last_bytes\":" + r.bytes +
    ",\"capabilities\":" + r.caps + ",\"at_ms\":" + r.atMs + "}";
}


uint32_t retainedChecksum(const SerialDiagnosticsRetainedState &state) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&state);
  uint32_t checksum = 2166136261UL;
  for (size_t i = 0; i < offsetof(SerialDiagnosticsRetainedState, checksum); ++i) {
    checksum = (checksum ^ bytes[i]) * 16777619UL;
  }
  return checksum;
}

void saveRetainedChecksum() { // Caller owns diagnosticsMux; no allocation or I/O inside the lock.
  retainedState.checksum = retainedChecksum(retainedState);
}

String diagnosticJsonText(const char *text) { // Markers are bounded printable ASCII, with JSON metacharacters escaped.
  String result("\"");
  for (size_t i = 0; text[i] && i < 64; ++i) {
    if (text[i] == '\\' || text[i] == '"') result += '\\';
    result += text[i];
  }
  result += '"';
  return result;
}

static String currentAllocationFailureJson() {
  if (__atomic_exchange_n(&allocationCallbackBusy, 1U, __ATOMIC_ACQUIRE)) return "null";
  const AllocationFailureRecord failure = retainedAllocationFailure;
  const AllocationFailureOrigin origin = allocationFailureOrigin;
  __atomic_store_n(&allocationCallbackBusy, 0U, __ATOMIC_RELEASE);
  String result = allocationFailureJson(failure);
  if (!result.length() || result == "null") return "null";
  result.remove(result.length() - 1);
  result += String(",\"internal_dma_count\":") + origin.internalDmaFailures +
      ",\"core\":" + (failure.count ? String(origin.core) : String("null")) +
      ",\"interrupt\":" + (origin.interrupt ? "true" : "false") +
      ",\"task\":" + (origin.task[0] ? diagnosticJsonText(origin.task) : String("null")) +
      ",\"first_packet_dma\":";
  const PacketDmaFailure &first = origin.firstPacket;
  if (!first.bytes) return result + "null}";
  result += String("{\"bytes\":") + first.bytes + ",\"at_ms\":" + first.atMs +
      ",\"task\":" + diagnosticJsonText(first.task) + ",\"addresses\":[";
  for (uint8_t i = 0; i < first.depth; ++i) {
    if (i) result += ',';
    result += String("\"0x") + String(first.addresses[i], HEX) + '"';
  }
  return result + "]}}";
}

String taskSampleJson(const RuntimeTaskSample &sample, uint32_t now, bool current) {
  if (!sample.seen) return "null";
  String result = String("{\"core\":") + sample.core + ",\"sampled_ms\":" + sample.sampledMs +
      ",\"stack_high_water_bytes\":" + sample.stackHighWaterBytes;
  if (current) result += String(",\"sample_age_ms\":") + static_cast<uint32_t>(now - sample.sampledMs);
  return result + '}';
}

String actionJson(const SerialDiagnosticsRetainedState &state) {
  if (!state.actionPresent) return "null";
  return String("{\"name\":") + diagnosticJsonText(state.action) + ",\"at_ms\":" + state.actionAtMs +
      ",\"result_code\":" + state.actionResultCode + '}';
}

const char *resetReasonText(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_UNKNOWN: return "unknown";
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "other_watchdog";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "unrecognized";
  }
}

void printHelp() { // Keep the recovery command contract visible at every fresh connection.
  Serial.println("Solstice serial monitor 115200 8N1");
  Serial.println("Commands: help, status, devices, transport, outputs, debug, watch on|off");
  Serial.println("Control: charger <configured device ID> start|stop; use devices to list IDs");
  Serial.println("Control: generator start|stop"); // Cooling follows the assigned cabinet sensor automatically.
  Serial.println("JBD heater/FET/reset commands are evidence-gated and rejected without current identity and readback");
  Serial.print("solstice> ");
}

void dispatchLine() { // Route one complete line and always return the prompt to the owner.
  serialCommand[serialCommandLength] = '\0';
  String command(serialCommand);
  command.trim();
  serialCommandLength = 0;
  if (!command.length()) {
    Serial.print("solstice> ");
    return;
  }
  if (command.equalsIgnoreCase("help")) {
    printHelp();
    return;
  }
  if (command.equalsIgnoreCase("status")) {
    if (statusCallback) statusCallback();
    // Keep the normal read-only status query useful during a crash watch while
    // preserving the existing device and output lines supplied by firmware. 
    printSerialDiagnosticsSystemStatus();
  } else if (command.equalsIgnoreCase("debug")) {
    printSerialDiagnosticsSystemStatus();
  } else if (command.equalsIgnoreCase("watch on")) {
    serialWatchEnabled = true;
    serialDiagnosticsLastWatchMs = millis();
    Serial.println("DEBUG watch=on interval_ms=5000");
    printSerialDiagnosticsSystemStatus();
  } else if (command.equalsIgnoreCase("watch off")) {
    serialWatchEnabled = false;
    Serial.println("DEBUG watch=off");
  } else if (commandCallback) {
    if (!commandCallback(command)) Serial.println("ERR unsupported serial command");
  } else {
    Serial.println("ERR serial command router unavailable");
  }
  Serial.print("solstice> ");
}
} // namespace

void beginSerialDiagnostics(SerialDiagnosticsStatusCallback nextStatusCallback,
                            SerialDiagnosticsCommandCallback nextCommandCallback) {
  if (esp_reset_reason() == ESP_RST_POWERON || esp_reset_reason() == ESP_RST_BROWNOUT) retainedPanic.magic = 0;
  memcpy(runningPanicImage, esp_app_get_description()->app_elf_sha256, sizeof(runningPanicImage));
  set_arduino_panic_handler(capturePanic, nullptr);
  if (ESP.getPsramSize()) {
    // The packaged SDK has no reserved DMA pool. Prefer PSRAM for ordinary
    // allocations of any size. Drivers still request internal memory by capability.
    heap_caps_malloc_extmem_enable(0);
    generalAllocationInternalLimit = 0;
  }
  const auto failure = retainedAllocationFailure;
  if (failure.magic == ALLOCATION_FAILURE_MAGIC && failure.check == allocationFailureCheck(failure)) priorAllocationFailure = failure;
  retainedAllocationFailure = {ALLOCATION_FAILURE_MAGIC,0,0,0,0,ALLOCATION_FAILURE_MAGIC};
  allocationFailureOrigin = {};
  allocationHookRegistered = heap_caps_register_failed_alloc_callback(captureAllocationFailure) == ESP_OK;
  statusCallback = nextStatusCallback; // Bind status output to the shared firmware state.
  commandCallback = nextCommandCallback; // Bind control parsing to the existing safe command router.
  serialCommandLength = 0; // Discard any partial line left across a board reset.
  serialDiagnosticsStartedMs = millis();
  serialDiagnosticsLastWatchMs = serialDiagnosticsStartedMs;
  serialDiagnosticsLastHeartbeatMs = serialDiagnosticsStartedMs;
  serialDiagnosticsLoopCount = 0;
  const esp_reset_reason_t reason = esp_reset_reason();
  portENTER_CRITICAL(&diagnosticsMux);
  // Capture the old record before initializing any fields for this boot.
  priorBootValid = reason != ESP_RST_POWERON &&
      retainedState.magic == SERIAL_DIAGNOSTICS_RTC_MAGIC &&
      retainedState.checksum == retainedChecksum(retainedState) &&
      retainedState.action[sizeof(retainedState.action) - 1] == '\0';
  priorBootState = priorBootValid ? retainedState : SerialDiagnosticsRetainedState{};
  retainedState = SerialDiagnosticsRetainedState{};
  retainedState.magic = SERIAL_DIAGNOSTICS_RTC_MAGIC;
  retainedState.bootCount = priorBootState.bootCount + 1;
  retainedState.resetReason = static_cast<uint32_t>(reason);
  saveRetainedChecksum();
  diagnosticsInitialized = true;
  portEXIT_CRITICAL(&diagnosticsMux);
  Serial.println("Serial diagnostics ready");
  Serial.printf("RESET reason=%s code=%d boot_count=%lu prior_uptime_ms=%lu prior_loop_count=%lu prior_heartbeat_ms=%lu\n",
                resetReasonText(reason), static_cast<int>(reason),
                static_cast<unsigned long>(retainedState.bootCount),
                static_cast<unsigned long>(priorBootState.previousUptimeMs),
                static_cast<unsigned long>(priorBootState.previousLoopCount),
                static_cast<unsigned long>(priorBootState.previousHeartbeatMs));
  printSerialDiagnosticsSystemStatus();
  printHelp();
}

void serviceSerialDiagnostics() {
  const uint32_t now = millis();
  portENTER_CRITICAL(&diagnosticsMux);
  ++serialDiagnosticsLoopCount;
  serialDiagnosticsLastHeartbeatMs = now;
  const bool sampleDue = !retainedState.controlTask.seen ||
      static_cast<uint32_t>(now - retainedState.previousHeartbeatMs) >= SERIAL_HEARTBEAT_SAVE_MS;
  portEXIT_CRITICAL(&diagnosticsMux);
  if (sampleDue) {
    // Scheduler/heap queries happen outside the short shared-record lock.
    const RuntimeTaskSample sample{1, now, xPortGetCoreID(), static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr))};
    const uint32_t heapFree = ESP.getFreeHeap();
    const uint32_t heapMinimum = ESP.getMinFreeHeap();
    const uint32_t heapLargest = ESP.getMaxAllocHeap();
    const uint32_t psramFree = ESP.getFreePsram();
    portENTER_CRITICAL(&diagnosticsMux);
    retainedState.previousUptimeMs = static_cast<uint32_t>(now - serialDiagnosticsStartedMs);
    retainedState.previousLoopCount = serialDiagnosticsLoopCount;
    retainedState.previousHeartbeatMs = now;
    retainedState.controlTask = sample;
    retainedState.heapFreeBytes = heapFree;
    retainedState.heapMinimumBytes = heapMinimum;
    retainedState.heapLargestBytes = heapLargest;
    retainedState.psramFreeBytes = psramFree;
    retainedState.heapSampledMs = now;
    saveRetainedChecksum();
    portEXIT_CRITICAL(&diagnosticsMux);
  }
  if (serialWatchEnabled && static_cast<uint32_t>(now - serialDiagnosticsLastWatchMs) >= SERIAL_LIVENESS_REPORT_MS) {
    serialDiagnosticsLastWatchMs = now;
    printSerialDiagnosticsSystemStatus();
  }
  while (Serial.available() > 0) {
    const char received = static_cast<char>(Serial.read());
    if (received == '\r' || received == '\n') {
      dispatchLine();
      continue;
    }
    if (received == '\b' || received == 0x7f) {
      if (serialCommandLength) --serialCommandLength;
      continue;
    }
    if (received < 0x20 || received == 0x7f) continue; // Ignore control bytes other than line editing.
    if (serialCommandLength + 1 >= SERIAL_COMMAND_CAPACITY) {
      serialCommandLength = 0;
      Serial.println("ERR serial command too long");
      Serial.print("solstice> ");
      continue;
    }
    serialCommand[serialCommandLength++] = received;
  }
}

void printSerialDiagnosticsSystemStatus() {
  const uint32_t now = millis();
  const uint32_t uptimeMs = static_cast<uint32_t>(now - serialDiagnosticsStartedMs);
  Serial.printf("DEBUG uptime_ms=%lu loop_count=%lu heartbeat_age_ms=%lu heap_free=%lu heap_min=%lu heap_largest=%lu psram_found=%s psram_total=%lu psram_free=%lu psram_min=%lu psram_largest=%lu tasks=%lu core=%d\n",
                static_cast<unsigned long>(uptimeMs),
                static_cast<unsigned long>(serialDiagnosticsLoopCount),
                static_cast<unsigned long>(now - serialDiagnosticsLastHeartbeatMs),
                static_cast<unsigned long>(ESP.getFreeHeap()),
                static_cast<unsigned long>(ESP.getMinFreeHeap()),
                static_cast<unsigned long>(ESP.getMaxAllocHeap()),
                psramFound() ? "yes" : "no",
                static_cast<unsigned long>(ESP.getPsramSize()),
                static_cast<unsigned long>(ESP.getFreePsram()),
                static_cast<unsigned long>(ESP.getMinFreePsram()),
                static_cast<unsigned long>(ESP.getMaxAllocPsram()),
                static_cast<unsigned long>(uxTaskGetNumberOfTasks()),
                xPortGetCoreID());
}

void serviceWebTaskDiagnostics() {
  const uint32_t now = millis();
  portENTER_CRITICAL(&diagnosticsMux);
  const bool sampleDue = diagnosticsInitialized && (!retainedState.webTask.seen ||
      static_cast<uint32_t>(now - retainedState.webTask.sampledMs) >= SERIAL_HEARTBEAT_SAVE_MS);
  portEXIT_CRITICAL(&diagnosticsMux);
  if (!sampleDue) return;
  const RuntimeTaskSample sample{1, now, xPortGetCoreID(), static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr))};
  portENTER_CRITICAL(&diagnosticsMux);
  retainedState.webTask = sample;
  saveRetainedChecksum();
  portEXIT_CRITICAL(&diagnosticsMux);
}

void markCommissioningAction(const char *action, int32_t resultCode) {
  char bounded[64] = {};
  if (!action || !action[0]) return;
  // Callers supply a fixed operation name, never raw commands or credentials.
  for (size_t i = 0; i + 1 < sizeof(bounded) && action[i]; ++i) {
    const unsigned char value = static_cast<unsigned char>(action[i]);
    bounded[i] = value >= 0x20 && value <= 0x7e ? static_cast<char>(value) : '?';
  }
  const uint32_t now = millis();
  portENTER_CRITICAL(&diagnosticsMux);
  if (diagnosticsInitialized) {
    memcpy(retainedState.action, bounded, sizeof(bounded));
    retainedState.actionPresent = 1;
    retainedState.actionAtMs = now;
    retainedState.actionResultCode = resultCode;
    // Keep a current loop heartbeat with the action even between periodic saves.
    retainedState.previousUptimeMs = static_cast<uint32_t>(now - serialDiagnosticsStartedMs);
    retainedState.previousLoopCount = serialDiagnosticsLoopCount;
    retainedState.previousHeartbeatMs = serialDiagnosticsLastHeartbeatMs;
    saveRetainedChecksum();
  }
  portEXIT_CRITICAL(&diagnosticsMux);
}

String retainedPanicJson() {
  if (retainedPanic.magic != PANIC_RECORD_MAGIC || retainedPanic.frames > PANIC_FRAME_LIMIT || retainedPanic.core > 1) return "null";
  char hex[65];
  for (size_t i = 0; i < sizeof(retainedPanic.image); ++i) snprintf(hex + 2 * i, 3, "%02x", unsigned(retainedPanic.image[i]));
  String value = String("{\"image_id\":\"") + hex + "\",\"core\":" + uint32_t(retainedPanic.core) +
      ",\"reason_address\":\"0x" + String(uint32_t(retainedPanic.reasonAddress), HEX) + "\"" + // Use the retained ELF to identify static panic reasons.
      ",\"pc\":\"0x" + String(uint32_t(retainedPanic.pc), HEX) + "\",\"truncated\":" + (retainedPanic.truncated ? "true" : "false") +
      ",\"corrupt\":" + (retainedPanic.corrupt ? "true" : "false") + ",\"frames\":[";
  for (unsigned i = 0; i < retainedPanic.frames; ++i) {
    if (i) value += ',';
    value += String("\"0x") + String(uint32_t(retainedPanic.addresses[i]), HEX) + '"';
  }
  return value + "]}";
}

String internalDmaMemoryJson() {
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
  multi_heap_info_t info{};
  heap_caps_get_info(&info, caps);
  return String("{\"free_bytes\":") + info.total_free_bytes + ",\"largest_block_bytes\":" + info.largest_free_block +
      ",\"minimum_free_bytes\":" + info.minimum_free_bytes + ",\"allocation_failures\":" + currentAllocationFailureJson() + '}';
}

static String cpuRuntimeCountersJson() { // Expose comparable scheduler counters without stopping either CPU core.
#if !CONFIG_FREERTOS_SMP && CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_RUN_TIME_STATS_USING_ESP_TIMER && CONFIG_FREERTOS_RUN_TIME_COUNTER_TYPE_U32 && CONFIG_FREERTOS_NUMBER_OF_CORES == 2 // Use only the installed dual-core SDK's 32-bit counter contract.
  const uint32_t clock = static_cast<uint32_t>(portGET_RUN_TIME_COUNTER_VALUE()); // Match the SDK's wrapping 32-bit microsecond runtime clock.
  const uint32_t idle0 = static_cast<uint32_t>(ulTaskGetIdleRunTimeCounterForCore(0)); // Read the permanent core-0 idle task's accumulated counter.
  const uint32_t idle1 = static_cast<uint32_t>(ulTaskGetIdleRunTimeCounterForCore(1)); // Read the permanent core-1 idle task's accumulated counter.
  return String("{\"available\":true,\"utilization_available\":false,\"counter_note\":\"Idle time is recorded on task switches; these counters do not provide reliable instantaneous CPU load.\",\"counter_unit\":\"microseconds\",\"counter_bits\":32,\"clock\":") + clock + ",\"idle_core_0\":" + idle0 + ",\"idle_core_1\":" + idle1 + '}'; // Explicitly prevent stale idle counters from being mistaken for an accurate utilization sample.
#else // Other SDK configurations may not offer the same stable per-core counters.
  return "{\"available\":false}"; // Do not fabricate processor utilization when the counters are unavailable.
#endif
}

String runtimeDiagnosticsJson() {
  SerialDiagnosticsRetainedState current{}, previous{};
  uint32_t loops = 0, heartbeat = 0, started = 0;
  bool valid = false, initialized = false;
  // Copy fixed-size evidence atomically; all JSON allocation happens afterward.
  portENTER_CRITICAL(&diagnosticsMux);
  current = retainedState;
  previous = priorBootState;
  valid = priorBootValid;
  initialized = diagnosticsInitialized;
  loops = serialDiagnosticsLoopCount;
  heartbeat = serialDiagnosticsLastHeartbeatMs;
  started = serialDiagnosticsStartedMs;
  portEXIT_CRITICAL(&diagnosticsMux);
  const uint32_t now = millis();
  const esp_reset_reason_t reason = esp_reset_reason();
  String result;
  result.reserve(4096); // The diagnostics record belongs in available PSRAM, not radio heap.
  result = String("{\"initialized\":") + (initialized ? "true" : "false") +
      ",\"reset_reason\":{\"code\":" + static_cast<int>(reason) + ",\"name\":\"" + resetReasonText(reason) + "\"}" +
      ",\"boot_count\":" + current.bootCount + ",\"uptime_ms\":" + now +
      ",\"monitor_uptime_ms\":" + static_cast<uint32_t>(now - started) +
      ",\"loop_count\":" + loops + ",\"heartbeat_age_ms\":" + static_cast<uint32_t>(now - heartbeat) +
      ",\"retention\":\"RTC memory; power-loss persistence is not guaranteed\"" +
      ",\"retained_sample_interval_ms\":" + SERIAL_HEARTBEAT_SAVE_MS +
      ",\"control_task\":" + taskSampleJson(current.controlTask, now, true) +
      ",\"web_task\":" + taskSampleJson(current.webTask, now, true) +
      ",\"heap_free_bytes\":" + ESP.getFreeHeap() + ",\"heap_minimum_bytes\":" + ESP.getMinFreeHeap() +
      ",\"heap_largest_bytes\":" + ESP.getMaxAllocHeap() + ",\"psram_free_bytes\":" + ESP.getFreePsram() + // Keep the existing internal and external free-memory measurements.
      ",\"psram_total_bytes\":" + ESP.getPsramSize() + ",\"psram_minimum_bytes\":" + ESP.getMinFreePsram() + ",\"psram_largest_bytes\":" + ESP.getMaxAllocPsram() + // Expose external-memory size, low-water mark and contiguous capacity.
      ",\"cpu_runtime\":" + cpuRuntimeCountersJson() + // Publish raw core-idle evidence alongside the existing task and memory diagnostics.
      ",\"task_count\":" + static_cast<uint32_t>(uxTaskGetNumberOfTasks()) +
      ",\"last_action\":" + actionJson(current) + ",\"prior_boot_valid\":" + (valid ? "true" : "false") +
      ",\"allocator\":{\"general_internal_limit_bytes\":" + generalAllocationInternalLimit +
      ",\"failure_hook_registered\":" + (allocationHookRegistered ? "true" : "false") +
      ",\"current_failures\":" + currentAllocationFailureJson() +
      ",\"prior_boot_failures\":" + allocationFailureJson(priorAllocationFailure) + "}" +
      ",\"prior_boot\":";
  if (!valid) return result + "null}";
  result += String("{\"boot_count\":") + previous.bootCount + ",\"reset_reason_code\":" + previous.resetReason +
      ",\"monitor_uptime_ms\":" + previous.previousUptimeMs + ",\"loop_count\":" + previous.previousLoopCount +
      ",\"heartbeat_ms\":" + previous.previousHeartbeatMs +
      ",\"control_task\":" + taskSampleJson(previous.controlTask, now, false) +
      ",\"web_task\":" + taskSampleJson(previous.webTask, now, false) +
      ",\"heap_free_bytes\":" + (previous.controlTask.seen ? String(previous.heapFreeBytes) : String("null")) +
      ",\"heap_minimum_bytes\":" + (previous.controlTask.seen ? String(previous.heapMinimumBytes) : String("null")) +
      ",\"heap_largest_bytes\":" + (previous.controlTask.seen ? String(previous.heapLargestBytes) : String("null")) +
      ",\"psram_free_bytes\":" + (previous.controlTask.seen ? String(previous.psramFreeBytes) : String("null")) +
      ",\"heap_sampled_ms\":" + (previous.controlTask.seen ? String(previous.heapSampledMs) : String("null")) +
      ",\"last_action\":" + actionJson(previous) + "}}";
  return result;
}
