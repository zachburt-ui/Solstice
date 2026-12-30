/*
 * Configured JBD Bluetooth battery measurements.
 *
 * The pinned BMS is reached through legacy BLE service FF00, notifications on
 * FF01, and requests on FF02. Frames are checksum-validated before decoding.
 * Each session owns its own voltage, signed current, SOC, temperatures,
 * cells, FETs, protections, balancing, heater state, and the reported hardware
 * identity. The installed profile is commissioned as JBD SP04S060 L4S 300A,
 * software revision 98. Published FC control has been rejected by this BMS;
 * owner-approved timed E4 requests remain separate from physical heater readback.
 */
#include <BLEDevice.h> // Bring in BLEDevice.h so this file can use its declarations.
#include <atomic>

static BLEUUID jbdServiceUuid((uint16_t)0xFF00);
static BLEUUID jbdNotifyUuid((uint16_t)0xFF01);
static BLEUUID jbdWriteUuid((uint16_t)0xFF02);
// Bind all mutable BLE, decoder, command and guard state to one configured pack.
struct JbdSession : public BLEClientCallbacks { // Only the discovery radio is shared between sessions.
  BatteryState &batteryState; // House automation continues to use the original installed state object.
  RadioSignal &jbdBluetoothSignal; // Report the signal of the connected peer only.
  const bool isHouse; // Additional batteries never take over the house automation inputs.
  char deviceId[sizeof(ModularDeviceRecord::id)]{}; // Stable registry owner for this pack.
  char jbdMac[18]{}, jbdHardwareId[32]{}; // Keep a bounded copy while a discovery worker is running.
  uint8_t jbdSoftwareVersion=0; // An empty pairing never permits a write.
  uint32_t assignedAt=0; // Fair rotation uses elapsed time, including through rollover.
  JbdSession(BatteryState &measurements,RadioSignal &signal,bool house):batteryState(measurements),jbdBluetoothSignal(signal),isHouse(house){} // Bind storage for the lifetime of all callbacks.
  bool matches(const ModularDeviceRecord *d) const { // Match both the record and the authenticated hardware tuple.
    return d && d->used && d->enabled && d->family==ModularDeviceFamily::JBD_BATTERY && !strcmp(deviceId,d->id) && !strcasecmp(jbdMac,d->address) && !strcmp(jbdHardwareId,d->jbdHardwareId) && jbdSoftwareVersion==d->jbdSoftwareVersion; // A new peer always starts fresh.
  } // End connection identity comparison.
  void assign(const ModularDeviceRecord *d) { // The shared scanner must be idle before changing these fields.
    strlcpy(deviceId,d?d->id:"",sizeof(deviceId)); strlcpy(jbdMac,d?d->address:"",sizeof(jbdMac)); // Never match a nearby unconfigured device.
    strlcpy(jbdHardwareId,d?d->jbdHardwareId:"",sizeof(jbdHardwareId)); jbdSoftwareVersion=d?d->jbdSoftwareVersion:0; // Preserve paired control credentials by record.
    assignedAt=millis(); jbdBluetoothSignal=RadioSignal{}; beginJbdBms(); // Wait for live hardware identification before permitting switches.
  } // End binding.
  BLEClient *jbdClient = nullptr;
  BLERemoteCharacteristic *jbdNotify = nullptr;
  BLERemoteCharacteristic *jbdWrite = nullptr;
  BLEAdvertisedDevice *jbdTarget = nullptr;
  std::atomic<bool> jbdConnectionRefreshRequested{false}; // Transfer a settings change to the controller task.
  enum class JbdConnectPhase : uint8_t { Idle, Opening, Ready }; // Transfer a single pinned connection between control and discovery.
  std::atomic<JbdConnectPhase> jbdConnectPhase{JbdConnectPhase::Idle}; // Prevent another scan or configuration refresh from destroying the selected peer.
  portMUX_TYPE jbdLinkMux=portMUX_INITIALIZER_UNLOCKED; // Publish the live session and disconnect notification in order.
  std::atomic<uint32_t> jbdDisconnectEpoch{0}; // Reject a completed discovery invalidated by any disconnect.
  uint32_t jbdAttemptDisconnectEpoch=0, jbdOpenUs=0, jbdOpenPasses=0, jbdWorkerStack=0, jbdAllocationFallbacks=0; // Keep the last measured control-side outcome.
  struct JbdOpenedLink { // Only the connection owner writes this result until publication.
    BLERemoteCharacteristic *notify=nullptr, *write=nullptr; // Do not expose either characteristic to control until both are available.
    uint32_t durationUs=0, passes=0, freeStack=0; bool usable=false; // Capture the work duration and concurrent control passes.
  };
  JbdOpenedLink jbdOpened; // Reuse one bounded result for the selected battery.
  // Monotonic evidence for each read-only connection attempt; no recovery writes.
  uint32_t jbdDiscoveryStartedMs = 0, jbdMatchedMs = 0, jbdAttemptMs = 0;
  uint32_t jbdFirstBasicMs = 0, jbdFirstCellsMs = 0, jbdConnectionAttempts = 0;
  void markJbdDiscoveryStarted() {
    if (!batteryState.jbdConnected && (!jbdDiscoveryStartedMs || jbdFirstBasicMs)) { jbdDiscoveryStartedMs = millis(); jbdFirstBasicMs = jbdFirstCellsMs = 0; }
  }
  String jbdConnectionDiagnosticsJson() {
    return String("{\"discovery_started_ms\":") + jbdDiscoveryStartedMs +
        ",\"matched_ms\":" + jbdMatchedMs + ",\"attempt_ms\":" + jbdAttemptMs +
        ",\"first_basic_ms\":" + jbdFirstBasicMs + ",\"first_cells_ms\":" + jbdFirstCellsMs +
        ",\"attempts\":" + jbdConnectionAttempts + ",\"opening\":" + (jbdConnectPhase.load(std::memory_order_acquire)==JbdConnectPhase::Opening ? "true" : "false") + // Separate current background work from a usable battery.
        ",\"open_us\":" + jbdOpenUs + ",\"control_passes_during_open\":" + jbdOpenPasses + ",\"connection_stack_free_bytes\":" + jbdWorkerStack + ",\"synchronous_fallbacks\":" + jbdAllocationFallbacks + // Report installed resource and control progress.
        ",\"discovery_to_basic_ms\":" + (jbdFirstBasicMs && jbdDiscoveryStartedMs ? String(jbdFirstBasicMs-jbdDiscoveryStartedMs) : String("null")) + "}";
  }
  std::atomic<bool> jbdConnectRequested{false}; // Publish the selected peer after the discovery callback has copied it.
  uint8_t jbdRx[160]{};
  size_t jbdRxLength = 0;
  uint32_t nextJbdQueryMs = 0;
  bool jbdCellQueryNext = false; // Keep the cell request after the first current sample in each pair.
  bool jbdExtraBasicNext = false; // Refresh amps once during the former gap between cell surveys.
  bool jbdIdentityQueryDue = false; // Obtain one validated live identity per BLE session; retry missed reads.
  uint32_t nextJbdIdentityQueryMs = 0; // Retry a missed read without starving normal telemetry.
  uint32_t lastJbdControlMs = 0;
  uint32_t lastJbdHeaterControlMs = 0; // Keep heater command rate limiting independent from MOSFET control.
  volatile uint8_t jbdControlRegister = 0;
  volatile uint8_t jbdControlStatus = 0xFF;
  volatile bool jbdControlResponse = false;
  volatile uint32_t jbdControlResponseMs = 0;
  #if __has_include("LocalHeaterProfile.h") // Keep the verified installation identity outside the public source tree.
  #include "LocalHeaterProfile.h" // This installation supplies its separately verified profile for the matching hardware.
  #else // No device-specific profile is included with the public distribution.
  static constexpr char VERIFIED_JBD_HARDWARE_ID[] = ""; // An empty profile cannot authorize a battery heater.
  #endif // Retain the normal live identity, revision and battery protection checks.
  static constexpr uint32_t JBD_TIMED_HEATER_REFRESH_MS = 3000UL;
  static constexpr uint32_t JBD_TIMED_HEATER_ACK_MS = 2000UL;
  static constexpr uint32_t JBD_TIMED_HEATER_WINDOW_MS = 10000UL;
  bool jbdTimedPulseSent = false;
  bool jbdTimedHeaterQueued = false;
  uint32_t jbdTimedHeaterQueuedMs = 0;
  uint8_t jbdTimedMissedReplies = 0;
  uint32_t jbdTimedRetryAfterMs = 0, jbdTimedRetrySampleMs = 0;
  bool jbdTimedHeaterBusy() { return batteryState.heaterTimedPending; }

  // Diagnostic transactions run on the existing cooperative BLE owner, never in
  // a blocking HTTP request. No saved settings or autonomous BMS policy are changed.
  uint8_t jbdHeatTestPhase = 0; // 0 idle, 1 queued, 2 ACK, 3 readback, 4 FC run, 5 E4 observation, 6 E4 pair wait.
  bool jbdHeatTestStart = false, jbdHeatTestStopAccepted = false;
  bool jbdHeatTestAck = false, jbdHeatTestPriorOn = false;
  bool jbdHeatTestMustStop = false;
  uint8_t jbdHeatTestStatus = 0xFF, jbdHeatTestStopRetries = 0;
  int8_t jbdHeatTestStartC = 0, jbdHeatTestStopC = 0;
  uint32_t jbdHeatTestDeadline = 0, jbdHeatTestSample = 0;
  uint32_t jbdHeatTestStopAcceptedMs = 0, jbdHeatTestEndMs = 0;
  bool jbdHeatVendorTest = false, jbdHeatVendorSeenOn = false;
  bool jbdHeatVendorAttentionReported = false;
  uint8_t jbdHeatVendorRemaining = 0, jbdHeatVendorSent = 0;
  uint32_t jbdHeatVendorRepeatAtMs = 0;

  static uint16_t readBe16(const uint8_t *data) { return (data[0] << 8) | data[1]; }
  static int16_t readBeS16(const uint8_t *data) { return static_cast<int16_t>(readBe16(data)); }

  /* Frames require DD/77 markers, exact payload length, and the JBD 16-bit
   * two's-complement checksum before any field can update battery state. */
  static bool validJbdFrame(const uint8_t *frame, size_t length) {
    if (length < 7 || frame[0] != 0xDD || frame[length - 1] != 0x77 || length != frame[3] + 7U) return false;
    uint16_t sum = 0;
    for (size_t index = 2; index < 4U + frame[3]; ++index) sum += frame[index]; // JBD replies checksum status, length, and payload, including nonzero error status.
    return static_cast<uint16_t>(0U - sum) == readBe16(frame + 4 + frame[3]);
  }

  // Explicit diagnostic frames share the existing BLE owner. Nothing is restored
  // or retried, and raw replies never establish production heater eligibility.
  struct JbdConsolePacket {
    uint32_t sequence = 0, atMs = 0;
    uint16_t length = 0;
    bool transmitted = false;
    uint8_t bytes[160] = {};
  };
  using JbdConsoleTrace = std::array<JbdConsolePacket, 32>;
  JbdConsolePacket jbdConsoleFallback;
  JbdConsolePacket *jbdConsolePackets = &jbdConsoleFallback;
  uint32_t jbdConsoleCapacity = 1;

  void prepareJbdConsoleMemory() {
    if (jbdConsolePackets != &jbdConsoleFallback) return;
    void *memory = heap_caps_malloc_prefer(sizeof(JbdConsoleTrace), 2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!memory) return;
    auto *trace = new (memory) JbdConsoleTrace{};
    jbdConsolePackets = trace->data();
    jbdConsoleCapacity = trace->size();
  }
  portMUX_TYPE jbdConsoleMux = portMUX_INITIALIZER_UNLOCKED;
  uint32_t jbdConsoleSequence = 0, jbdConsoleLastRxMs = 0;
  uint32_t jbdWireLastTxMs = 0;
  uint8_t jbdWirePendingReads = 0;
  uint8_t jbdConsolePhase = 0;
  uint8_t jbdConsoleTx[127] = {}, jbdConsoleRx[160] = {};
  size_t jbdConsoleTxLength = 0, jbdConsoleRxLength = 0;
  uint32_t jbdConsoleQueuedMs = 0, jbdConsoleTxMs = 0, jbdConsoleRxMs = 0;
  bool jbdConsoleReplyReady = false;
  char jbdConsoleResult[96] = "Idle; no console transaction requested";

  bool jbdConsoleBusy() { return jbdConsolePhase != 0; }

  void captureJbdConsolePacket(const uint8_t *frame, size_t length, bool transmitted) {
    if (length > sizeof(jbdConsoleRx)) return;
    portENTER_CRITICAL(&jbdConsoleMux);
    const uint32_t sequence = ++jbdConsoleSequence;
    JbdConsolePacket &packet = jbdConsolePackets[(sequence - 1U) % jbdConsoleCapacity];
    packet.sequence = sequence; packet.atMs = millis();
    packet.length = length; packet.transmitted = transmitted;
    memcpy(packet.bytes, frame, length);
    if (transmitted) {
      jbdWireLastTxMs = packet.atMs;
      if (frame[1] == 0xA5 && frame[2] >= 0x03 && frame[2] <= 0x05)
        jbdWirePendingReads |= static_cast<uint8_t>(1U << (frame[2] - 0x03));
    } else if (frame[1] >= 0x03 && frame[1] <= 0x05) {
      jbdWirePendingReads &= static_cast<uint8_t>(~(1U << (frame[1] - 0x03)));
    }
    if (!transmitted) {
      jbdConsoleLastRxMs = packet.atMs;
      if (jbdConsolePhase == 2 && !jbdConsoleReplyReady && frame[1] == jbdConsoleTx[2]) {
        memcpy(jbdConsoleRx, frame, length);
        jbdConsoleRxLength = length; jbdConsoleRxMs = packet.atMs;
        jbdConsoleReplyReady = true;
      }
    }
    portEXIT_CRITICAL(&jbdConsoleMux);
  }

  static int jbdConsoleNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }

  static bool parseJbdConsoleFrame(const char *text, uint8_t *frame, size_t &length) {
    length = 0; int high = -1;
    for (; *text; ++text) {
      if (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') continue;
      const int nibble = jbdConsoleNibble(*text);
      if (nibble < 0) return false;
      if (high < 0) high = nibble;
      else {
        if (length >= sizeof(jbdConsoleTx)) return false;
        frame[length++] = static_cast<uint8_t>((high << 4) | nibble); high = -1;
      }
    }
    if (high >= 0 || length < 7 || frame[0] != 0xDD ||
        (frame[1] != 0xA5 && frame[1] != 0x5A) ||
        length != static_cast<size_t>(frame[3]) + 7U || frame[length - 1] != 0x77) return false;
    uint16_t sum = 0;
    for (size_t i = 2; i < length - 3; ++i) sum += frame[i];
    return static_cast<uint16_t>(0U - sum) == readBe16(frame + length - 3);
  }

  // Permit BMS writes only with a live configured identity, fresh telemetry and the expected software version.
  bool jbdConsoleIdentityReady() {
    return !jbdConnectionRefreshRequested && batteryState.jbdConnected && jbdWrite && batteryState.jbdFresh() &&
        batteryState.hardwareIdLive && batteryState.hardwareIdKnown &&
        !strcmp(batteryState.hardwareId, jbdHardwareId) &&
        batteryState.softwareVersion == jbdSoftwareVersion;
  }

  // Only a confirmed charge-only stop in the current session can authorize an automatic release.
  struct PackChargeGuard { // One independent voltage and charge-switch state machine.
    JbdSession &owner; // Use the same link for measurements, requests and replies.
    explicit PackChargeGuard(JbdSession &session):owner(session){} // The controller task owns transitions. BLE notifications only publish replies and readings.
    std::atomic<bool> rawChargeOn{false},chargeLocked{false},expectLock{false}; // Exchange switch feedback and command intent between BLE and control.
    uint32_t feedbackSession=0; // Written only by the receiver, independent of controller ownership.
    bool wasUnlocked=false; // Conduction can change under load while the software switch remains stopped.
    bool chargeSwitch(bool conducting,bool dischargeOn,uint16_t flags){ // Decode one complete basic-information reply.
      const uint32_t epoch=owner.jbdDisconnectEpoch.load(std::memory_order_acquire); // Bind feedback to the actual BLE connection.
      const bool sameLink=feedbackSession==epoch; // A late reply cannot transfer lock history across reconnect.
      if(!sameLink){feedbackSession=epoch;chargeLocked=false;} // Reset only the receiver’s own interpretation.
      rawChargeOn=conducting; // Keep the raw electrical indication available to diagnostics.
      if(!(flags&softwareLock))chargeLocked=false; // Unlock must clear the software stop before enabling the charge path.
      else if(!dischargeOn)chargeLocked=!conducting; // A stopped discharge switch can own the lock independently.
      else if(!conducting||(sameLink&&expectLock.load(std::memory_order_acquire)))chargeLocked=true; // Require a seen charge stop or a new lock after an acknowledged charge-only stop.
      return conducting&&!chargeLocked; // Heater current cannot impersonate a software unlock.
    } // Reporting a software stop never grants automatic release ownership.
    bool holding=false,owned=false,pending=false,releasing=false,ack=false,discharge=false; // Keep intent separate from physical readback.
    uint32_t session=0,sent=0,sample=0,safeSince=0,lastSafe=0,lastStop=0; // Use elapsed times so rollover cannot clear a stop.
    uint32_t attempts=0,verifiedStops=0,verifiedResumes=0,failures=0; // Report actual outcomes independently.
    static constexpr uint16_t cellLimitMv=3650; // Use the commissioned four-group ceiling without floating-point rounding.
    uint16_t highestCellMv() const { // Zero means the BMS has not supplied a usable full set.
      if(!owner.batteryState.cellsFresh()||owner.batteryState.cellCount!=4)return 0; // Never reuse an old session or a short reply.
      uint16_t highest=0; // Compare the original integer millivolts.
      for(size_t i=0;i<4;++i){ // The verified pack reports four series groups.
        const uint16_t mv=owner.batteryState.cellMv[i]; // Read each reported value once.
        if(!mv||mv==UINT16_MAX)return 0; // Invalid entries cannot qualify a release.
        if(mv>highest)highest=mv; // A single elevated group must not be averaged away.
      } // All four readings came from the current complete frame.
      return highest; // Return the maximum in millivolts.
    } // No extra BLE request is needed.
    bool cellsPermitCharge() const { // Use the same strict release condition for manual and automatic starts.
      const uint16_t mv=highestCellMv(); // Inspect the current frame before enabling charge.
      return mv>0&&mv<cellLimitMv; // Missing readings and equality both block an enable.
    } // The pack threshold stays independent.
    bool busy() const {return pending;} // Share one command channel with diagnostics and manual control.
    void cancelOwnership(){owned=false;safeSince=lastSafe=0;} // No automatic release after an ambiguous or external action.
    void observeSession(uint32_t link){ // A new link cannot establish who disabled charging.
      if(session==link)return; // Remain in the same verified session.
      if(pending)++failures; // Disconnect cannot count as an acknowledgement.
      expectLock=false; // End pending write intent without touching the Bluetooth receiver’s sample.
      pending=holding=ack=releasing=false;cancelOwnership();session=link;lastStop=0; // The real reported FET state still gates all chargers.
    } // Never infer ownership from an Off reading.
    static constexpr uint16_t softwareLock=0x1000U; // JBD bit 12 reports a software switch stop, independent of native faults.
    const char *releaseBlock="Waiting for battery readings"; // Show why an off switch cannot yet be released.
    const char *releaseReason() const { // Shared by deliberate charge restores and owned automatic stops.
      const auto &v=controllerConfig.chargeVoltage; // Respect the saved charge profile.
      if(!v.enabled||!v.valid()||!v.resumeCv||v.resumeCv>=1460)return "Check charge voltage settings"; // Require a valid recovery threshold.
      if(batteryChargeProtectionLatched()||(owner.batteryState.protectionFlags & ~softwareLock))return "Battery protection active"; // A real fault still vetoes charging.
      if(!cellsPermitCharge())return "Check cell voltages"; // Require all four groups below their limit.
      if(!owner.batteryState.temperaturesFresh()||!isfinite(owner.batteryState.minimumTemperatureC())||!isfinite(owner.batteryState.maximumTemperatureC()))return "Waiting for battery temperatures"; // Reject incomplete samples.
      if(owner.batteryState.minimumTemperatureC()<=0||owner.batteryState.maximumTemperatureC()>=45)return "Battery temperature outside charge range"; // Keep every probe inside the charging envelope.
      if(lroundf(owner.batteryState.jbdVoltageV.value*100.0f)>v.resumeCv)return "Waiting for battery voltage to fall"; // Check the pack itself first.
      bool observed=false; // The external charger has no dedicated connection sensor.
      for(size_t i=0;i<controllerCount;++i){ // Any high live bus reading vetoes release.
        const auto &c=controllers[i];if(!c.enabled)continue; // Exclude removed chargers.
        const auto &terminal=c.batteryVoltageV; // All registered chargers share the battery bus.
        if(!terminal.fresh(CONTROLLER_STALE_MS)||!isfinite(terminal.value)||terminal.value<=0)continue; // One absent peer cannot invalidate other measurements.
        if(lroundf(terminal.value*100.0f)>=v.pauseCv)return "Charger voltage still high"; // Never reconnect onto a measured high bus.
        observed=true; // Require at least one usable independent terminal reading.
      } // Check every live terminal, including those after a missing one.
      return observed?nullptr:"Waiting for charger voltage"; // Missing all terminal data remains a block.
    } // Charge permission and command ownership are independent.
    bool releaseReady() const {return !releaseBlock&&safeSince&&lastSafe-safeSince>=30000U;} // Expose a completed window without advancing it.
    bool settled(uint32_t stamp,bool safe){ // Count actual consecutive readings rather than polling the same packet.
      if(!safe){lastSafe=safeSince=0;return false;} // Restart the safe interval after any failed check.
      if(!safeSince||stamp-lastSafe>BATTERY_STALE_MS)safeSince=stamp; // A missing reporting interval cannot provide recovery evidence.
      lastSafe=stamp;return stamp-safeSince>=30000U; // Match the existing thirty-second voltage hold.
    }
    void service(){ // Advance on normal loop passes without waiting for a BLE reply.
      const uint32_t now=millis();observeSession(owner.jbdDisconnectEpoch.load(std::memory_order_acquire)); // Cancel release ownership on a broken link.
      const bool trusted=VERIFIED_JBD_HARDWARE_ID[0]&&owner.jbdConsoleIdentityReady()&&!strcmp(owner.batteryState.hardwareId,VERIFIED_JBD_HARDWARE_ID)&&owner.batteryState.softwareVersion==98&& // Require a live match with this commissioned BMS.
        owner.batteryState.jbdVoltageV.fresh(BATTERY_STALE_MS)&&isfinite(owner.batteryState.jbdVoltageV.value)&&owner.batteryState.jbdVoltageV.value>0; // Never act on a cached or invalid voltage.
      if(!trusted){releaseBlock="Waiting for battery readings";safeSince=lastSafe=0;return;} // Normal identity and telemetry polling continues.
      const uint32_t basic=owner.batteryState.jbdSampleMs; // A subsequent basic frame verifies the reported switch states.
      const bool cellHigh=highestCellMv()>=cellLimitMv; // Stop at the first fresh group at or above 3.650 V.
      const bool high=cellHigh||lroundf(owner.batteryState.jbdVoltageV.value*100.0f)>1460; // 14.60 V is the inclusive upper end of the installed pack range.
      if(pending){ // No other MOS command can claim this reply.
        if(owner.jbdControlResponse&&owner.jbdControlRegister==0xFB){ // A successful write alone does not prove isolation.
          owner.jbdControlResponse=false;ack=owner.jbdControlStatus==0&&owner.jbdControlResponseMs-sent<=1500U; // Check the response belongs to this request.
          if(ack){expectLock=!releasing&&wasUnlocked;sample=basic;owner.nextJbdQueryMs=now;owner.jbdCellQueryNext=false;} // Require another basic frame after the reply.
        } // Let ordinary polling continue while awaiting confirmation.
        if(ack&&basic!=sample&&owner.batteryState.chargeFet==releasing&&owner.batteryState.dischargeFet==discharge&&(!releasing||!high)){ // Require both switch states on the same connection.
          pending=expectLock=false;owned=holding=!releasing;safeSince=lastSafe=0; // A confirmed stop alone can be released later.
          if(releasing){++verifiedResumes;logEvent("info",owner.deviceId,"Battery charging restored after voltage recovery");} // Record only a proven release.
          else{++verifiedStops;logEvent("warning",owner.deviceId,"High battery voltage. Charge switch confirmed off");} // Record the actual isolated charge path.
        }else if(now-sent>=4500U||(releasing&&high)){ // Never wait on a failed resume while high voltage is present.
          pending=expectLock=false;++failures;cancelOwnership(); // Never infer permission to switch on after a timeout.
          logEvent("critical",owner.deviceId,"Battery charge switch could not be verified"); // Keep failed confirmation visible.
        }else return; // No synchronous waits in the control loop.
      }
      if(high&&owner.batteryState.chargeFet&&!holding){ // Do not claim a switch already opened by the BMS or operator.
        holding=true;lastStop=0;cancelOwnership(); // Inhibit other chargers before issuing the independent stop.
        logEvent("critical",owner.deviceId,cellHigh?"Cell group at or above 3.65 V. Blocking charging":"Battery above 14.60 V. Blocking charging"); // Record the reason even if transmission is delayed.
      } // Remain inhibited through a failed stop.
      if(owned&&owner.batteryState.chargeFet){cancelOwnership();holding=high;} // A separate unlock ends automatic ownership.
      const bool resume=!owner.batteryState.chargeFet; // Manual stops may be assessed but never adopted.
      if(resume)releaseBlock=releaseReason(); // A high bus or stale sample immediately resets the window.
      const bool ready=settled(basic,resume&&!high&&!releaseBlock); // Never advance from wall time alone.
      if(!resume)releaseBlock=nullptr; // The switch is already on.
      if(!holding||(resume&&(!owned||!ready)))return; // Reconnects and operator stops always require a deliberate command.
      if(owner.jbdTimedHeaterBusy()||owner.jbdConsoleBusy()||owner.jbdHeatTestPhase||owner.jbdHeatTestMustStop)return; // Serialize existing transactions without taking their replies.
      if(!resume&&lastStop&&now-lastStop<10000U)return; // Bound retries after a missing or negative confirmation.
      if(owner.jbdConnectionRefreshRequested||session!=owner.jbdDisconnectEpoch.load(std::memory_order_acquire))return; // Reject a stale connection at transaction start.
      const uint8_t payload[2]={0x01,static_cast<uint8_t>(resume?0:1)}; // Address charge alone. Never send a discharge unlock as a side effect.
      if(!resume)lastStop=now; // Track only stop retries, never delay the first stop.
      wasUnlocked=!(owner.batteryState.protectionFlags&softwareLock); // Only a new lock can confirm a charge-only stop under load.
      releasing=resume;discharge=owner.batteryState.dischargeFet;sent=now;sample=basic;ack=false;owner.jbdControlResponse=false; // Capture the expected independent state before transmission.
      ++attempts;pending=owner.sendJbdPayload(0x5A,0xFB,payload,sizeof(payload)); // An initiated write is not a verified state.
      owner.lastJbdControlMs=now; // Keep operator commands outside this transaction.
      if(!pending){++failures;cancelOwnership();logEvent("critical",owner.deviceId,"Battery charge switch request failed");} // A failed release cannot be retried blindly.
    }
  };
  PackChargeGuard packGuard{*this}; // The voltage guard owns commands and acknowledgements only for this link. // Never restore permission to release from an old session.
  bool jbdOvervoltageHolding(){return packGuard.holding||packGuard.highestCellMv()>=PackChargeGuard::cellLimitMv;} // Keep managed charging inhibited during an unverified stop.
  String jbdOvervoltageJson(){ // Keep diagnostics separate from ordinary battery readings.
    const uint16_t highest=packGuard.highestCellMv(); // Match the cell snapshot to the active rule.
    const char *reason=batteryState.chargeFet?"":packGuard.releaseBlock?packGuard.releaseBlock:packGuard.releaseReady()?"":"Checking safe voltage for 30 seconds"; // Only show a current reason.
    return String("{\"cell_limit_mv\":")+String(PackChargeGuard::cellLimitMv)+",\"highest_cell_mv\":"+(highest?String(highest):String("null"))+ // Missing data is not zero volts.
      ",\"cell_high\":"+(highest>=PackChargeGuard::cellLimitMv?"true":"false")+",\"holding\":"+(packGuard.holding?"true":"false")+",\"pending\":"+(packGuard.pending?"true":"false")+ // Expose a transmitted command separately from an observed stop.
      ",\"charge_conducting\":"+(packGuard.rawChargeOn?"true":"false")+",\"charge_software_locked\":"+(packGuard.chargeLocked?"true":"false")+ // Distinguish actual MOS reports from a software stop.
      ",\"charge_ready\":"+(packGuard.releaseReady()?"true":"false")+",\"charge_wait\":\""+reason+"\""+ // Separate manual recovery readiness from ownership.
      ",\"owned\":"+(packGuard.owned?"true":"false")+",\"attempts\":"+String(packGuard.attempts)+ // Only a confirmed stop grants release eligibility.
      ",\"stops\":"+String(packGuard.verifiedStops)+",\"resumes\":"+String(packGuard.verifiedResumes)+",\"failures\":"+String(packGuard.failures)+"}"; // Bounded counters survive reconnects.
  }

  bool queueJbdConsoleTransaction(const String &command) {
    if (!command.startsWith("jbd tx ")) return false;
    uint8_t frame[127]; size_t length = 0;
    if (!parseJbdConsoleFrame(command.c_str() + 7, frame, length)) {
      strlcpy(jbdConsoleResult, "Rejected: invalid JBD frame, length or checksum", sizeof(jbdConsoleResult));
      return false;
    }
    if(packGuard.busy()||(frame[1]==0x5A&&frame[2]==0xFB)){strlcpy(jbdConsoleResult,"Use the battery controls for charge protection",sizeof(jbdConsoleResult));return false;} // Keep raw writes out of the switch transaction.
    if (jbdConsoleBusy() || jbdTimedHeaterBusy() || jbdHeatTestPhase || jbdHeatTestMustStop || !jbdConsoleIdentityReady()) {
      strlcpy(jbdConsoleResult, "Rejected: BMS transaction busy or fresh configured identity missing", sizeof(jbdConsoleResult));
      return false;
    }
    if (frame[1] == 0x5A && (!batteryState.temperaturesFresh() || batteryState.protectionFlags)) {
      strlcpy(jbdConsoleResult, "Rejected: writes require fresh temperatures and no battery faults", sizeof(jbdConsoleResult));
      return false;
    }
    portENTER_CRITICAL(&jbdConsoleMux);
    memcpy(jbdConsoleTx, frame, length); jbdConsoleTxLength = length;
    jbdConsoleRxLength = 0; jbdConsoleReplyReady = false;
    jbdConsoleTxMs = jbdConsoleRxMs = 0;
    jbdConsoleQueuedMs = millis(); jbdConsolePhase = 1;
    portEXIT_CRITICAL(&jbdConsoleMux);
    strlcpy(jbdConsoleResult, "Queued; no frame transmitted yet", sizeof(jbdConsoleResult));
    return true;
  }

  void serviceJbdConsole() {
    if (!jbdConsoleBusy()) return;
    const uint32_t now = millis();
    if (!jbdConsoleIdentityReady() || (jbdConsoleTx[1] == 0x5A &&
        (!batteryState.temperaturesFresh() || batteryState.protectionFlags))) {
      portENTER_CRITICAL(&jbdConsoleMux); jbdConsolePhase = 0; portEXIT_CRITICAL(&jbdConsoleMux);
      strlcpy(jbdConsoleResult, "Cancelled: connection, identity or freshness changed; not retried", sizeof(jbdConsoleResult));
      return;
    }
    if (jbdConsolePhase == 1) {
      if (now - jbdConsoleQueuedMs < 200UL) return;
      portENTER_CRITICAL(&jbdConsoleMux);
      const bool quiet = now - jbdConsoleLastRxMs >= 200UL;
      portEXIT_CRITICAL(&jbdConsoleMux);
      if (!quiet) {
        if (now - jbdConsoleQueuedMs < 1000UL) return;
        portENTER_CRITICAL(&jbdConsoleMux); jbdConsolePhase = 0; portEXIT_CRITICAL(&jbdConsoleMux);
        strlcpy(jbdConsoleResult, "Cancelled: pending replies did not settle; no frame sent", sizeof(jbdConsoleResult));
        return;
      }
      portENTER_CRITICAL(&jbdConsoleMux);
      jbdConsoleTxMs = now; jbdConsolePhase = 2;
      portEXIT_CRITICAL(&jbdConsoleMux);
      captureJbdConsolePacket(jbdConsoleTx, jbdConsoleTxLength, true);
      jbdWrite->writeValue(jbdConsoleTx, jbdConsoleTxLength, false);
      strlcpy(jbdConsoleResult, "Frame submitted; waiting for matching-register reply", sizeof(jbdConsoleResult));
      return;
    }
    portENTER_CRITICAL(&jbdConsoleMux);
    const bool replied = jbdConsoleReplyReady;
    portEXIT_CRITICAL(&jbdConsoleMux);
    if (replied || now - jbdConsoleTxMs >= 2000UL) {
      portENTER_CRITICAL(&jbdConsoleMux); jbdConsolePhase = 0; portEXIT_CRITICAL(&jbdConsoleMux);
      strlcpy(jbdConsoleResult, replied ? "Matching-register reply captured; inspect raw status/readback" :
          "Response timeout; not retried", sizeof(jbdConsoleResult));
      jbdCellQueryNext = false; nextJbdQueryMs = now;
    }
  }

  static String jbdConsoleHex(const uint8_t *bytes, size_t length) {
    static const char hex[] = "0123456789ABCDEF";
    String out; out.reserve(length * 2U);
    for (size_t i = 0; i < length; ++i) { out += hex[bytes[i] >> 4]; out += hex[bytes[i] & 15]; }
    return out;
  }

  String jbdConsoleDiagnosticsJson(bool includeTrace) {
    uint8_t reply[160]; size_t replyLength; uint32_t sequence, receivedMs; bool ready;
    portENTER_CRITICAL(&jbdConsoleMux);
    replyLength = jbdConsoleRxLength; memcpy(reply, jbdConsoleRx, replyLength);
    sequence = jbdConsoleSequence; receivedMs = jbdConsoleRxMs; ready = jbdConsoleReplyReady;
    portEXIT_CRITICAL(&jbdConsoleMux);
    String out = String("{\"busy\":") + (jbdConsoleBusy() ? "true" : "false") +
        ",\"result\":\"" + jbdConsoleResult + "\",\"tx_ms\":" + jbdConsoleTxMs +
        ",\"rx_ms\":" + receivedMs + ",\"response_received\":" + (ready ? "true" : "false") +
        ",\"response_status\":" + (ready && replyLength >= 7 ? String(reply[2]) : String("null")) +
        ",\"tx_hex\":\"" + jbdConsoleHex(jbdConsoleTx, jbdConsoleTxLength) +
        "\",\"rx_hex\":\"" + jbdConsoleHex(reply, replyLength) + "\"";
    if (!includeTrace) return out + "}";
    out += ",\"trace\":[";
    const uint32_t count = min(sequence, jbdConsoleCapacity);
    bool comma = false;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t wanted = sequence - count + i + 1;
      JbdConsolePacket packet;
      portENTER_CRITICAL(&jbdConsoleMux); packet = jbdConsolePackets[(wanted - 1U) % jbdConsoleCapacity]; portEXIT_CRITICAL(&jbdConsoleMux);
      if (packet.sequence != wanted) continue;
      if (comma) out += ','; comma = true;
      out += String("{\"sequence\":") + packet.sequence + ",\"ms\":" + packet.atMs +
          ",\"direction\":\"" + (packet.transmitted ? "tx" : "rx") + "\",\"hex\":\"" +
          jbdConsoleHex(packet.bytes, packet.length) + "\"}";
    }
    return out + "]}";
  }

  /* Register 0x03 owns pack values/FETs/protections/temperatures; 0x04 owns cell
   * millivolts; 0x05 reports the hardware identity. Units and signed current
   * are converted only after validation. */
  void handleJbdFrame(const uint8_t *frame, size_t length) {
    if (!validJbdFrame(frame, length)) return;
    captureJbdConsolePacket(frame, length, false);
    const uint8_t reg = frame[1], status = frame[2], dataLength = frame[3];
    const uint8_t *data = frame + 4;
    if (reg == 0x00 || reg == 0x01 || reg == 0x0A || reg == 0xE4 || reg == 0xFB || reg == 0xFC) {
      jbdControlRegister = reg; jbdControlStatus = status; jbdControlResponseMs = millis(); jbdControlResponse = true; // Publish the received timestamp before making the reply available.
    }
    if (status) return;
    if (reg == 0x03 && dataLength >= 23) {
      const size_t temperatures = min(static_cast<size_t>(data[22]), MAX_TEMPERATURES);
      if (dataLength < 23 + temperatures * 2) return;
      const uint8_t mosStatus = data[20]; // Keep the complete JBD MOS byte because bit 7 selects current/capacity units.
      const float unitScale = (mosStatus & 0x80U) ? 0.1f : 0.01f; // JBD protocol uses 100 mA/100 mAh when the high bit is set, otherwise 10 mA/10 mAh.
      batteryState.jbdVoltageV.set(readBe16(data) / 100.0f); // Store the decoded reading together with its freshness information.
      batteryState.jbdCurrentCounts = readBeS16(data + 2); // Keep an exact copy of the signed register for diagnostics.
      batteryState.jbdMaPerCount = (mosStatus & 0x80U) ? 100U : 10U; // Name the BMS-selected current step in milliamps.
      batteryState.jbdCurrentA.set(batteryState.jbdCurrentCounts * unitScale); // Preserve the signed device reading without any display compensation.
      batteryState.remainingAh.set(readBe16(data + 4) * unitScale); // Preserve the BMS remaining-capacity value.
      batteryState.nominalCapacityAh.set(readBe16(data + 6) * unitScale); // Preserve the BMS nominal-capacity value.
      batteryState.jbdPowerW.set(batteryState.jbdVoltageV.value * batteryState.jbdCurrentA.value); // Normalize battery power with the project sign convention.
      batteryState.jbdSocPct.set(data[19]); // Store the decoded reading together with its freshness information.
      batteryState.reportedCellCount = data[21]; // Do not truncate the expected count to make an incomplete frame fit.
      if (batteryState.cellCount != batteryState.reportedCellCount) batteryState.jbdCellSampleMs = 0; // A changed pack size invalidates previous measurements.
      batteryState.protectionFlags = readBe16(data + 16);
      batteryState.dischargeFet = (mosStatus & 0x02U) != 0; // Retain independent discharge readback.
      batteryState.chargeFet = packGuard.chargeSwitch((mosStatus & 0x01U)!=0,batteryState.dischargeFet,batteryState.protectionFlags); // Keep a confirmed switch stop through heating current.
      batteryState.heaterOn = mosStatus & 0x08; // Bit 3 is the documented JBD heater-running indication.
      batteryState.heaterStateKnown = true; // Mark heater telemetry valid with the basic-info frame.
      batteryState.heaterSampleMs = millis(); // Use elapsed milliseconds since boot to track heater telemetry timing.
      batteryState.balanceLowMask = readBe16(data + 12); // Preserve the low-side balance bitmap.
      batteryState.balanceHighMask = readBe16(data + 14); // Preserve the high-side balance bitmap.
      batteryState.balancing = batteryState.balanceLowMask || batteryState.balanceHighMask; // Expose active BMS balancing.
      batteryState.cycleCount = readBe16(data + 8); // Preserve the BMS cycle count from basic information.
      batteryState.softwareVersion = data[18]; // Preserve the BMS software revision from basic information.
      batteryState.temperatureCount = temperatures;
      for (size_t index = 0; index < temperatures; ++index) batteryState.temperaturesC[index] = readBe16(data + 23 + index * 2) / 10.0f - 273.15f; // JBD transmits absolute temperature as 273.15 C plus the reported value.
      if (!jbdFirstBasicMs) jbdFirstBasicMs = millis();
      const uint32_t receivedMs = millis(); // Count a complete, accepted basic report only.
      batteryState.jbdIntervalMs = batteryState.jbdSampleMs ? receivedMs - batteryState.jbdSampleMs : 0; // Never bridge a reconnect or count a cell notification as new amps.
      batteryState.jbdSampleMs = receivedMs; // Publish the same arrival time used to calculate the interval.
    } else if (reg == 0x04) { // Handle the alternative case when the preceding condition does not apply.
      if (!dataLength || (dataLength & 1) || dataLength / 2 > MAX_CELLS || dataLength / 2 != batteryState.reportedCellCount) { batteryState.cellCount = 0; batteryState.jbdCellSampleMs = 0; return; } // Partial packs must never be reported as balanced.
      batteryState.cellCount = dataLength / 2; // Copy exactly the advertised number of cells.
      for (size_t index = 0; index < batteryState.cellCount; ++index) batteryState.cellMv[index] = readBe16(data + index * 2);
      if (!jbdFirstCellsMs) jbdFirstCellsMs = millis();
      batteryState.jbdCellSampleMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    } else if (reg == 0x05 && dataLength) { // Handle the hardware identity response.
      const size_t copyLength = min(static_cast<size_t>(dataLength), sizeof(batteryState.hardwareId) - 1U); // Bound the identity copy to the shared state buffer.
      memcpy(batteryState.hardwareId, data, copyLength); // Preserve the reported hardware identity for commissioning and diagnostics.
      batteryState.hardwareId[copyLength] = '\0'; // Terminate the identity for safe API and log output.
      batteryState.hardwareIdKnown = copyLength > 0; // Mark identity valid only when the response contained text.
      batteryState.hardwareIdLive = copyLength > 0; // Mark the identity as live only after a validated 0x05 response.
      jbdIdentityQueryDue = false;
      batteryState.heaterProtocolSupported = VERIFIED_JBD_HARDWARE_ID[0] && batteryState.hardwareIdLive && !strcmp(batteryState.hardwareId, VERIFIED_JBD_HARDWARE_ID); // The installed live identity is the verified heated SP04S060 profile.
      if (!batteryState.heaterProtocolSupported) batteryState.heaterControlVerified = false; // Do not retain control proof after an identity mismatch.
      logEvent(batteryState.heaterProtocolSupported ? "info" : "error", deviceId, String("JBD hardware identity: ") + batteryState.hardwareId + (batteryState.heaterProtocolSupported ? "; timed E4 heater profile" : "; installed profile mismatch"));
    }
  }

  void jbdNotification(BLERemoteCharacteristic *sender, uint8_t *data, size_t length, bool) {
    if (jbdConnectionRefreshRequested || !batteryState.jbdConnected || sender!=jbdNotify) return; // Accept frames only from the published connection to the currently configured peer.
    for (size_t index = 0; index < length; ++index) {
      if (!jbdRxLength && data[index] != 0xDD) continue;
      if (jbdRxLength >= sizeof(jbdRx)) jbdRxLength = 0;
      jbdRx[jbdRxLength++] = data[index];
      if (jbdRxLength >= 4) {
        size_t expected = jbdRx[3] + 7U;
        if (expected > sizeof(jbdRx)) jbdRxLength = 0;
        else if (jbdRxLength == expected) { handleJbdFrame(jbdRx, jbdRxLength); jbdRxLength = 0; } // Handle the alternative case when the preceding condition does not apply.
      }
    }
  }

    void onConnect(BLEClient *) override {}
    void onDisconnect(BLEClient *) override {
      portENTER_CRITICAL(&jbdLinkMux); ++jbdDisconnectEpoch; batteryState.jbdConnected=false; jbdNotify=nullptr; jbdWrite=nullptr; portEXIT_CRITICAL(&jbdLinkMux); // Revoke this session before a late worker result can publish its pointers.
      batteryState.heaterTimedRequested = false;
      batteryState.heaterTimedPending = false;
      batteryState.heaterTimedWaiting = false;
      jbdTimedHeaterQueued = false;
      batteryState.heaterEnergyAccepted = false; batteryState.heaterStateKnown = false; batteryState.hardwareIdLive = false; batteryState.heaterCommandRetrySuppressed = false; batteryState.heaterCommandRetryStatus = 0xFF; batteryState.heaterControlVerified = false; batteryState.heaterLastCommandVerified = false; jbdIdentityQueryDue = false; // Clear live telemetry while retaining the commissioned installed profile.
      // Discard partial notification and pending response state so a reconnect
      // cannot join a new frame to the stale prefix from the failed session.
      jbdRxLength = 0; jbdControlResponse = false; jbdControlRegister = 0; jbdControlStatus = 0xFF;
      jbdHeatTestStopAccepted = false; // Stop-first evidence never crosses a BLE session.
      logEvent("warning", deviceId, "JBD BLE disconnected"); // Record this event so it can be inspected later.
    }

  uint32_t jbdConnectedMs = 0;
  uint32_t nextJbdRssiMs = 0; // Sample connected-link strength slowly enough to avoid disturbing telemetry.

  void handleJbdAdvertisement(BLEAdvertisedDevice &device) {
    if (jbdConnectionRefreshRequested || !jbdMac[0]) return; // Removed batteries must not reconnect by wildcard service discovery.
    if (batteryState.jbdConnected || jbdConnectRequested || jbdConnectPhase.load(std::memory_order_acquire)!=JbdConnectPhase::Idle) return;
    String address = device.getAddress().toString().c_str();
    const bool pinnedAddress = jbdMac[0] && address.equalsIgnoreCase(jbdMac); // Keep the commissioned physical identity explicit.
    const bool advertisedJbdService = device.haveServiceUUID() && device.isAdvertisingService(jbdServiceUuid); // Preserve the service advertisement when the BLE stack exposes it.
    if (!pinnedAddress && !advertisedJbdService) return; // Accept a pinned address even when this scan result omits its service list; live identity verification remains mandatory after connect.
    if (jbdMac[0] && !pinnedAddress) return; // Reject every non-commissioned address before opening a GATT client.
    jbdBluetoothSignal.set(device.getRSSI()); // Preserve measured range evidence before attempting the GATT connection.
    if (jbdTarget) delete jbdTarget;
    jbdTarget = new BLEAdvertisedDevice(device);
    jbdMatchedMs = millis();
    jbdConnectRequested = true;
  }

  bool sendJbdPayload(uint8_t operation, uint8_t reg, const uint8_t *payload, size_t payloadLength) { // Send a JBD frame with an arbitrary payload length.
    if (!jbdWrite || !batteryState.jbdConnected || payloadLength > 120) return false; // Check transport and frame bounds before writing.
    uint8_t frame[127] = {0xDD, operation, reg, static_cast<uint8_t>(payloadLength)};
    size_t length = payloadLength + 7U;
    uint16_t sum = frame[2] + frame[3]; // JBD requests checksum register, length, and payload for both reads and writes.
    for (size_t index = 0; index < payloadLength; ++index) { frame[4 + index] = payload[index]; sum += payload[index]; } // Copy and checksum the arbitrary payload.
    uint16_t checksum = static_cast<uint16_t>(0U - sum);
    frame[length - 3] = checksum >> 8; frame[length - 2] = checksum; frame[length - 1] = 0x77;
    captureJbdConsolePacket(frame, length, true);
    jbdWrite->writeValue(frame, length, false); // Send without blocking on a GATT write response; the JBD frame response is checked separately.
    return true;
  }

  bool sendJbd(uint8_t operation, uint8_t reg, uint16_t value, bool withValue) { // Keep the established short-write helper for existing commands.
    uint8_t payload[2] = {static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)}; // Encode the established big-endian two-byte value.
    return sendJbdPayload(operation, reg, withValue ? payload : nullptr, withValue ? sizeof(payload) : 0U); // Send through the common frame builder.
  }

  bool waitJbdResponse(uint8_t reg, uint32_t timeoutMs, uint8_t &status) { // Wait for the response belonging to one documented JBD command.
    status = 0xFF; // Use 0xFF to distinguish no response from a returned BMS status.
    uint32_t deadline = millis() + timeoutMs; // Use elapsed milliseconds since boot to track timing without waiting.
    while (static_cast<int32_t>(deadline - millis()) > 0) { // Continue only while this condition holds.
      if (jbdControlResponse && jbdControlRegister == reg) { status = jbdControlStatus; jbdControlResponse = false; return status == 0; } // Return both acknowledgement and the exact BMS status.
      delay(2); // Yield briefly so other tasks and the radio can run.
    }
    return false;
  }

  void openPinnedJbdLink(bool detached) { // Perform blocking BLE operations without reading registry or battery state.
    const uint32_t start=micros(), passes=completedControlPasses.load(std::memory_order_relaxed); // Measure the complete handshake and independent control progress.
    auto &link=jbdOpened; // The selected peer, client and result are owned exclusively until the release below.
    if (jbdClient && jbdTarget && jbdClient->connectTimeout(jbdTarget,10000)) { // Preserve the existing connect deadline and advertised address type.
      BLERemoteService *service=jbdClient->getService(jbdServiceUuid); // Discover only the commissioned JBD service.
      if (service) { link.notify=service->getCharacteristic(jbdNotifyUuid); link.write=service->getCharacteristic(jbdWriteUuid); } // Resolve the read and write endpoints from the same session.
      if (link.notify && link.write && link.notify->canNotify()) { const uint32_t generation=jbdAttemptDisconnectEpoch; // Bind notifications to one link and registration.
        link.notify->registerForNotify([this,generation](BLERemoteCharacteristic *c,uint8_t *data,size_t count,bool notify){ // Dispatch even identical register numbers by owning connection.
          if (generation==jbdDisconnectEpoch.load(std::memory_order_acquire)) jbdNotification(c,data,count,notify); // Discard late frames from a previous connection.
        }); link.usable=jbdClient->isConnected(); } // The first verified battery frame still proves live telemetry.
      if (!link.usable && jbdClient->isConnected()) jbdClient->disconnect(); // Release an unusable GATT connection before discovery retries.
    }
    link.durationUs=micros()-start; link.passes=completedControlPasses.load(std::memory_order_relaxed)-passes; link.freeStack=detached ? uxTaskGetStackHighWaterMark(nullptr) : 0; // Measure this attempt before releasing its task.
    jbdConnectPhase.store(JbdConnectPhase::Ready,std::memory_order_release); // No worker access to this peer or result follows publication.
  }
  static void jbdConnectionTask(void *argument) { static_cast<JbdSession *>(argument)->openPinnedJbdLink(true); vTaskDelete(nullptr); } // Release the temporary internal stack after each connection.
  void startJbdConnection() { // Called by control after the scanner has released its target.
    jbdAttemptMs=millis(); ++jbdConnectionAttempts; jbdFirstBasicMs=jbdFirstCellsMs=0; // Mark the beginning of this particular attempt.
    jbdRxLength=0; jbdControlResponse=false; jbdControlRegister=0; jbdControlStatus=0xFF; // Clear partial frames and acknowledgements from any older session.
    jbdOpened=JbdOpenedLink{}; jbdAttemptDisconnectEpoch=jbdDisconnectEpoch.load(std::memory_order_acquire); // Bind publication to this physical connection attempt.
    if (!jbdClient) { jbdClient=BLEDevice::createClient(); if (jbdClient) jbdClient->setClientCallbacks(this); } // Register the same disconnect observer for every session.
    jbdConnectPhase.store(JbdConnectPhase::Opening,std::memory_order_release); jbdConnectRequested=false; // Keep the radio reserved continuously from advertisement to result.
    if (xTaskCreatePinnedToCore(jbdConnectionTask,"JBD connect",4608,this,1,nullptr,0)!=pdPASS) { ++jbdAllocationFallbacks; openPinnedJbdLink(false); } // Preserve battery communication if a temporary task cannot be allocated.
  }
  bool publishJbdConnection() { // Called after the worker has finished all access to the selected peer.
    jbdOpenUs=jbdOpened.durationUs; jbdOpenPasses=jbdOpened.passes; jbdWorkerStack=jbdOpened.freeStack; // Publish measured cost even for an unsuccessful handshake.
    const bool selected=jbdTarget && jbdMac[0] && String(jbdTarget->getAddress().toString().c_str()).equalsIgnoreCase(jbdMac); // A replacement or removal must acquire its own identity.
    bool live=selected && !jbdConnectionRefreshRequested && jbdOpened.usable && jbdClient && jbdClient->isConnected(); // Keep the SDK query outside the critical section.
    portENTER_CRITICAL(&jbdLinkMux); live=live && jbdAttemptDisconnectEpoch==jbdDisconnectEpoch.load(std::memory_order_relaxed); // Serialize against the physical disconnect callback.
    if (live) { jbdNotify=jbdOpened.notify; jbdWrite=jbdOpened.write; batteryState.jbdSampleMs=0; batteryState.jbdCellSampleMs=0; batteryState.jbdConnected=true; } // Demand fresh basic and cell frames after every reconnect.
    portEXIT_CRITICAL(&jbdLinkMux); // Release immediately after publishing these pointers and stamps.
    if (!live) { if (jbdClient && jbdClient->isConnected()) jbdClient->disconnect(); return false; } // Discard a stale or incomplete result without issuing a BMS command.
    batteryState.hardwareIdLive = false; // Require a fresh 0x05 identity response before issuing heater control.
    batteryState.heaterCommandRetrySuppressed = false; // A new BLE session is an explicit re-arm after a prior live BMS rejection.
    batteryState.heaterCommandRetryStatus = 0xFF; // Clear the previous session's rejection status.
    batteryState.heaterControlVerified = false; // A command must be proven again for each BLE session.
    batteryState.heaterProtocolSupported = jbdHardwareId[0] && !strcmp(jbdHardwareId, VERIFIED_JBD_HARDWARE_ID); // Use the commissioned profile while the live identity query is in flight.
    jbdConnectedMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    jbdCellQueryNext = false; // Start every new connection with basic information.
    jbdExtraBasicNext = false; // Get the first cell set promptly even if the prior connection ended between queries.
    batteryState.heaterDraw.reset(); // Never carry a heater reference across a reconnect.
    batteryState.jbdIntervalMs = 0; // A new interval needs two valid reports on this link.
    jbdIdentityQueryDue = true; // Refresh the installed identity without delaying the finalized heater path.
    nextJbdIdentityQueryMs = millis();
    nextJbdQueryMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    logEvent("info", deviceId, "JBD BLE connected"); // Record this event so it can be inspected later.
    return true;
  }

  void beginJbdBms() {
    /* Discovery is owned by the shared passive scanner in Victron_BLE.ino. This
     * initializer explicitly resets transport state so a warm reboot cannot
     * present stale battery data while the pinned BMS is rediscovered. */
    batteryState.jbdConnected = false;
    batteryState.jbdSampleMs = 0;
    batteryState.jbdCellSampleMs = 0;
    jbdConnectRequested = false;
    jbdRxLength = 0;
    jbdIdentityQueryDue = false; // Clear the identity refresh state until the next connection.
    batteryState.heaterStateKnown = false; // Do not retain heater state across a disconnected session.
    batteryState.heaterEnergyAccepted = false;
    batteryState.hardwareIdLive = false; // The saved profile is not a substitute for a live identity response.
    batteryState.heaterCommandRetrySuppressed = false; // Do not carry a session-specific rejection through a restart.
    batteryState.heaterCommandRetryStatus = 0xFF; // Clear the restart-time rejection status.
    batteryState.heaterControlVerified = false; // Clear session-specific control proof.
    batteryState.heaterLastCommandVerified = false; // Clear the last transaction result.
    batteryState.softwareVersion = jbdSoftwareVersion; // Retain the commissioned software revision until a live frame refreshes it.
    strlcpy(batteryState.hardwareId, jbdHardwareId, sizeof(batteryState.hardwareId)); // Retain the commissioned installed profile while telemetry is offline.
    batteryState.hardwareIdKnown = jbdHardwareId[0] != '\0'; // Keep installed identity knowledge separate from live telemetry freshness.
    batteryState.heaterProtocolSupported = VERIFIED_JBD_HARDWARE_ID[0] && batteryState.hardwareIdKnown && !strcmp(jbdHardwareId, VERIFIED_JBD_HARDWARE_ID); // Use the verified installed profile.
  }

  bool jbdConnectionPending() { return jbdConnectRequested || jbdConnectPhase.load(std::memory_order_acquire)!=JbdConnectPhase::Idle; } // Keep a queued connection from being starved by the next scan.

  void requestJbdConnectionRefresh() { jbdConnectionRefreshRequested = true; } // No BLE operation runs inside an HTTP settings transaction.

  void serviceJbdChargeGuard(){packGuard.service();} // Called only by the controller loop, never from inside a manual command.
  void serviceJbdBms(bool permitOpen = true) {
    const auto phase=jbdConnectPhase.load(std::memory_order_acquire); // Only control may publish usable characteristics or free the selected advertisement.
    if (phase==JbdConnectPhase::Opening) return; // Let the rest of the control loop run while GATT waits.
    if (phase==JbdConnectPhase::Ready) { // The worker has released the peer on both success and failure.
      if (!publishJbdConnection() && !jbdConnectionRefreshRequested) logEvent("warning",deviceId,"Battery connection or service discovery failed; waiting for fresh advertisement"); // Preserve failure observability.
      jbdConnectPhase.store(JbdConnectPhase::Idle,std::memory_order_release); // The scanner may select a new peer only after publication or rejection.
    }
    if (jbdConnectionRefreshRequested) {
      if (bleScannerActive()) return; // Let callbacks finish before releasing their selected peer.
      jbdConnectRequested = false;
      if (jbdClient && jbdClient->isConnected()) jbdClient->disconnect();
      if (jbdTarget) { delete jbdTarget; jbdTarget = nullptr; }
      jbdNotify = nullptr; jbdWrite = nullptr; jbdRxLength = 0;
      batteryState = BatteryState{}; // Forget all readings before admitting a different peer.
      packGuard.observeSession(++jbdDisconnectEpoch); // A removed or replaced pack cannot inherit a pending request.
      packGuard.rawChargeOn=false; packGuard.chargeLocked=false; // Invalidate the prior FET observation.
      jbdTimedHeaterQueued=jbdAutomaticHeatCycle=jbdTimedPulseSent=false; // Never resume a former pack's request.
      jbdTimedRetryAfterMs=jbdTimedRetrySampleMs=lastJbdControlMs=lastJbdHeaterControlMs=0; // Begin with no inherited cooldown.
      jbdConsolePhase=0; jbdConsoleReplyReady=false; jbdWirePendingReads=0; // A reply from the removed peer is no longer usable.
      jbdConsoleSequence=0; jbdFirstBasicMs=jbdFirstCellsMs=0; // Forget prior console entries and discovery evidence. // A replacement identity must earn its own readings and live control evidence.
      jbdControlResponse = false; jbdIdentityQueryDue = false; nextJbdQueryMs = 0;
      jbdConnectionRefreshRequested = false;
      logEvent("info", deviceId, jbdMac[0] ? "Battery connection changed; waiting for its advertisement" : "Battery removed from configuration");
      return;
    }
    if (jbdConnectRequested) {
      if (!permitOpen) return; // A different pack owns the current connection attempt.
      /* The shared scanner callback can discover the BMS before its timed scan
       * has completed. Do not open a GATT client while that scan still owns the
       * Bluetooth host; wait for scanComplete() to release it first. */
      if (bleScannerActive()) return; // Keep the JBD connection transaction outside the active discovery window.
      logEvent("info",deviceId,"Shared scan finished; attempting pinned battery connection"); // Timestamp the owner handoff.
      startJbdConnection(); return; // Continue control while the GATT handshake completes.
    }
    if (!batteryState.jbdConnected) return;
    /* A BLE link can remain established after the peripheral stops delivering
     * useful data. Tear down that dead session so passive discovery can find the
     * pinned BMS again and reconnect it without a reboot or manual action. */
    const bool noInitialSample = !batteryState.jbdSampleMs && millis() - jbdConnectedMs > 10000; // Use elapsed milliseconds since boot to track timing without waiting.
    const bool sampleStopped = batteryState.jbdSampleMs && millis() - batteryState.jbdSampleMs > BATTERY_STALE_MS * 2; // Use elapsed milliseconds since boot to track timing without waiting.
    if (noInitialSample || sampleStopped) {
      logEvent("warning", deviceId, "JBD telemetry stopped; reconnecting automatically"); // Record this event so it can be inspected later.
      if (jbdClient) jbdClient->disconnect();
      return;
    }
    if (jbdConsoleBusy()) return; // One explicit transaction owns the wire briefly; normal polling resumes after its timeout/reply.
    if (jbdTimedHeaterBusy()) return;
    if (jbdClient && static_cast<int32_t>(millis() - nextJbdRssiMs) >= 0) {
      const int connectedRssi = jbdClient->getRssi();
      if (connectedRssi < 0) jbdBluetoothSignal.set(connectedRssi);
      nextJbdRssiMs = millis() + 10000UL;
    }
    if (static_cast<int32_t>(millis() - nextJbdQueryMs) < 0) return;
    // Keep identity and cell traffic at the existing cadence and insert one basic read in the former 1.7 s gap.
    if (jbdIdentityQueryDue && static_cast<int32_t>(millis() - nextJbdIdentityQueryMs) >= 0) {
      sendJbd(0xA5, 0x05, 0, false);
      nextJbdIdentityQueryMs = millis() + 5000UL;
      nextJbdQueryMs = millis() + 300;
    } else if (jbdCellQueryNext) { // The first basic frame still gets its 300 ms response window.
      if (sendJbd(0xA5, 0x04, 0, false)) { // Advance only after a successful cell request.
        jbdCellQueryNext = false; // Return to the basic register.
        jbdExtraBasicNext = true; // The next basic request is between cell surveys.
        nextJbdQueryMs = millis() + 700UL; // Allow cell replies to finish before the one second mark.
      } // Keep a failed request pending for the existing connection handler.
    } else if (sendJbd(0xA5, 0x03, 0, false)) { // Read voltage, signed current and pack protection flags together.
      jbdCellQueryNext = !jbdExtraBasicNext; // A cell request follows every other ordinary basic request.
      nextJbdQueryMs = millis() + (jbdExtraBasicNext ? 1000UL : 300UL); // Schedule from the actual send without bursts after a busy period.
      jbdExtraBasicNext = false; // Resume the paired basic and cell sequence.
    } // Heater and protection transactions above retain priority.
  }

  /* JBD documented protocol MOS control uses register 0xFB. Enabling requires
   * fresh protection-free telemetry; disabling remains allowed as a safe action. */
  bool requestJbdFets(bool chargeEnabled, bool dischargeEnabled, String &error) {
    if(packGuard.busy()){error="Battery protection is checking the charge switch";return false;} // Never race an automatic readback.
    if (!VERIFIED_JBD_HARDWARE_ID[0] || !jbdConsoleIdentityReady() || strcmp(batteryState.hardwareId, VERIFIED_JBD_HARDWARE_ID) || batteryState.softwareVersion != 98 || jbdConnectionRefreshRequested || packGuard.session != jbdDisconnectEpoch.load(std::memory_order_acquire)) { error="Waiting for battery connection"; return false; } // Never write a cached or changing battery.
    const bool chargeChange = chargeEnabled != batteryState.chargeFet; // Select exactly one requested direction.
    const bool dischargeChange = dischargeEnabled != batteryState.dischargeFet; // A concurrent state change cannot expand the request.
    if (chargeChange && dischargeChange) { error="Change one battery switch at a time"; return false; } // Never write a combined mask.
    if (!chargeChange && !dischargeChange) { error="Battery switch already in position"; return true; } // Do not reissue a matching command.
    const bool enable = chargeChange ? chargeEnabled : dischargeEnabled; // Off remains available under an inhibit.
    if (enable && (batteryState.protectionFlags & ~PackChargeGuard::softwareLock)) { error="Battery protection active"; return false; } // A software stop is the only clearable bit.
    if (chargeChange && enable) { // A manual release needs the same measured recovery as automatic release.
      const char *block = packGuard.releaseReason(); // Recheck every terminal immediately before sending.
      if (block) { error=block; return false; } // Explain the current condition to the owner.
      if (!packGuard.cellsPermitCharge() || !batteryState.jbdVoltageV.fresh(BATTERY_STALE_MS) || !isfinite(batteryState.jbdVoltageV.value) || batteryState.jbdVoltageV.value<=0 || !packGuard.releaseReady()) { error="Waiting for 30 seconds of safe readings"; return false; } // Never release a high or incomplete sample.
    } // A discharge operation cannot release a charge stop.
    if (dischargeChange && enable && (!batteryState.temperaturesFresh() || !batteryState.cellsFresh())) { error="Waiting for battery temperatures and cells"; return false; } // Keep incomplete battery reports read-only for restores.
    if (jbdTimedHeaterBusy()) { error = "Timed heater acknowledgement is pending"; return false; }
    if (jbdConsoleBusy()) { error = "BMS diagnostic transaction is active"; return false; }
    if (jbdHeatTestPhase || jbdHeatTestMustStop) { error = "Heater diagnostic owns the BMS command path"; return false; }
    if (!batteryState.jbdFresh()) { error = "JBD telemetry is stale"; return false; }
    if (lastJbdControlMs && millis() - lastJbdControlMs < 10000U) { error = "Wait 10 seconds between switch changes"; return false; } // Protect the battery command path.
    lastJbdControlMs = millis(); // Serialize manual changes with automatic stops.
    const uint8_t payload[2] = {static_cast<uint8_t>(chargeChange ? 0x01 : 0x00), static_cast<uint8_t>(enable ? 0 : 1)}; // FB single-direction selector, followed by unlock or stop.
    jbdControlResponse = false;
    uint8_t responseStatus = 0xFF; // Keep the exact MOS response status for the command result.
    const uint32_t linkEpoch = jbdDisconnectEpoch.load(std::memory_order_acquire); // Bind confirmation to this connection.
    const bool newChargeStop=chargeChange&&!enable&&!(batteryState.protectionFlags&PackChargeGuard::softwareLock); // A pre-existing lock is never a new acknowledgement.
    if (!sendJbdPayload(0x5A, 0xFB, payload, sizeof(payload)) || !waitJbdResponse(0xFB, 1500, responseStatus)) { error = "JBD MOSFET command failed"; return false; } // Require the documented acknowledgement.
    packGuard.expectLock=newChargeStop; // Bind the next basic read to the acknowledged charge-only command.
    const uint32_t previousBasic = batteryState.jbdSampleMs; // Require a sample newer than the acknowledgement.
    jbdCellQueryNext = false;
    nextJbdQueryMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    uint32_t deadline = millis() + 3000; // Use elapsed milliseconds since boot to track timing without waiting.
    while (static_cast<int32_t>(deadline - millis()) > 0) { // Continue only while this condition holds.
      serviceJbdBms(); // Maintain the battery connection and decode its readings.
      if (jbdDisconnectEpoch.load(std::memory_order_acquire) != linkEpoch) break; // A reconnect invalidates this request.
      if (batteryState.jbdFresh() && batteryState.jbdSampleMs != previousBasic && batteryState.chargeFet == chargeEnabled && batteryState.dischargeFet == dischargeEnabled) {
        packGuard.expectLock=false; // End the manual verification window.
        if (chargeChange) { packGuard.cancelOwnership(); packGuard.holding=false; } // Change charge ownership only after matching readback.
        error = "Battery switch confirmed"; return true;
      }
      delay(10); // Yield briefly so other tasks and the radio can run.
    }
    packGuard.expectLock=false; // A late report can never be attributed to this command.
    error = "JBD MOSFET readback mismatch";
    return false;
  }

  void recordJbdHeaterPreconditionFailure(const String &result) { // Record a rejected command without pretending the actuator was tested.
    batteryState.heaterLastCommand = 0; // No JBD command was sent.
    batteryState.heaterLastStatus = 0xFF; // No BMS response exists for a precondition failure.
    batteryState.heaterLastCommandAcknowledged = false; // No command could be acknowledged.
    batteryState.heaterLastCommandVerified = false; // No actuator state was verified.
    batteryState.heaterControlSampleMs = millis(); // Timestamp the rejection.
    strlcpy(batteryState.heaterControlResult, result.c_str(), sizeof(batteryState.heaterControlResult)); // Preserve the exact rejection reason.
  }

  void suppressJbdHeaterRetries(uint8_t status) { // Stop automatic repetition after the BMS has explicitly rejected a known command path.
    batteryState.heaterCommandRetrySuppressed = true; // Require a fresh BLE session before any further native heater attempt.
    batteryState.heaterCommandRetryStatus = status; // Preserve the exact BMS status that caused suppression.
    logEvent("error", (isHouse?"jbd_heater":deviceId), status == 0xFF ? String("Heater transaction not acknowledged; retries suppressed until BMS reconnect") : String("BMS rejected heater operation with status 0x") + String(status, HEX) + "; retries suppressed until BMS reconnect");
  }

  // Timed E4 requests are not physical heater readback. Off cancels refreshes;
  // the BMS ends the remaining pulse on its observed internal timer.
  bool jbdAutomaticHeatCycle = false; // A manual request must not qualify for automatic hysteresis.
  float jbdPreheatTemperatureC() { // Use the selected external pair for comfort only on the commissioned profile.
    if (!batteryState.hardwareIdLive || !batteryState.heaterProtocolSupported || batteryState.softwareVersion != 98) return NAN; // Bind the selection to the supported live identity.
    if (!batteryState.temperaturesFresh() || batteryState.temperatureCount != 3) return NAN; // Require the complete three-probe report.
    const auto &probes = batteryState.temperaturesC; // Keep the original order for reporting and all protective limits.
    for (size_t i = 0; i < 3; ++i) if (!isfinite(probes[i])) return NAN; // Never allow an invalid member to disappear from a comparison.
    return min(probes[1], probes[2]); // Either P2 or P3 can call for warmth and both must reach target.
  } // End the preheat measurement without changing the all-probe minimum.

  const char *automaticHeaterStopReason() { // Both policy and queued transmission use this one decision with the latest sample.
    const float preheatC = jbdPreheatTemperatureC(); // Keep P1 out of the demand calculation.
    const float warmestC = batteryState.maximumTemperatureC(); // Preserve the independent stop on every probe including P1.
    if (!isfinite(preheatC) || !isfinite(warmestC)) return "Battery temperatures unavailable"; // Cancel pending Auto work on incomplete data.
    const bool forCharging=isHouse && chargePreheatRequested(); // Never start a second pack's timed heater from a house battery request.
    const float target=forCharging?max(controllerConfig.chargeCurrentLimit.preheatTargetC,controllerConfig.batteryHeaterTargetC):controllerConfig.batteryHeaterTargetC; // Retain a small temperature buffer for charge starts.
    if (preheatC >= target) return "Both selected probes reached the preheat target"; // Return to normal heating once the colder cell probe is warm.
    if (warmestC >= controllerConfig.batteryHeaterStopC) return "Warmest probe reached the automatic limit before the pack reached target"; // The warm limit wins even if a cell is cold.
    if (forCharging || preheatC <= controllerConfig.batteryHeaterStartC) return nullptr; // Normal low-temperature maintenance remains available with no charger present.
    if (jbdAutomaticHeatCycle && batteryState.heaterTimedRequested) return nullptr; // Continue a real Auto request through the hysteresis band.
    return "Cell probes above the preheat start temperature"; // Remain idle when only the first probe is cold.
  } // No command or saved threshold changes during this calculation.

  bool jbdTimedHeaterReady(String &reason) {
    if (!controllerConfig.batteryHeaterControlEnabled || controllerConfig.batteryHeaterMode == BatteryHeaterMode::OFF) {
      reason = "Timed heater refresh is disabled"; return false;
    }
    if (!jbdConsoleIdentityReady() || !batteryState.heaterProtocolSupported ||
        strcmp(batteryState.hardwareId, VERIFIED_JBD_HARDWARE_ID) || batteryState.softwareVersion != 98) {
      reason = "Timed heater needs fresh configured BMS identity and readings"; return false;
    }
    if (!batteryState.temperaturesFresh() || !isfinite(batteryState.maximumTemperatureC()) ||
        !isfinite(batteryState.minimumTemperatureC())) {
      reason = "Timed heater needs fresh battery temperatures"; return false;
    }
    const bool chargeLocked = !batteryState.chargeFet && batteryState.dischargeFet; // The heating supply must remain available.
    const uint16_t allowed = 0x0020U | (chargeLocked ? 0x1000U : 0U); // Permit cold-charge inhibit and a charge-only software stop.
    if (!batteryState.dischargeFet || (batteryState.protectionFlags & ~allowed)) { // Never mask an additional fault or an unavailable discharge path.
      reason = "Battery protection stopped timed heater refresh"; return false;
    }
    if (controllerConfig.batteryHeaterMode == BatteryHeaterMode::AUTOMATIC) { // Recheck Auto after waiting for a quiet Bluetooth link.
      const char *stop = automaticHeaterStopReason(); // Use current readings at transmission time.
      if (stop) { reason = stop; return false; } // Cancel queued heat on either completion or warm-probe cutoff.
    } // Manual heating retains its separately saved maximum.
    if (!isfinite(controllerConfig.batteryHeaterMaximumC) || batteryState.maximumTemperatureC() >= controllerConfig.batteryHeaterMaximumC) { // Apply the absolute limit in both modes.
      reason = "Temperature limit stopped timed heater refresh"; return false;
    }
    return true;
  }

  void recordJbdTimedHeaterResult(const String &message) {
    batteryState.heaterCommandPath = JbdHeaterCommandPath::TIMED_E4;
    batteryState.heaterControlVerified = false;
    batteryState.heaterLastCommandVerified = false;
    batteryState.heaterControlSampleMs = millis();
    strlcpy(batteryState.heaterControlResult, message.c_str(), sizeof(batteryState.heaterControlResult));
  }

  // A missed reply is not a BMS rejection. Recover only after a newer safe sample.
  void deferJbdTimedHeater(const String &reason) {
    batteryState.heaterTimedPending = jbdTimedHeaterQueued = false;
    batteryState.heaterLastStatus = 0xFF;
    batteryState.heaterLastCommandAcknowledged = false;
    if (!batteryState.heaterTimedRequested) {
      batteryState.heaterTimedWaiting = false;
      recordJbdTimedHeaterResult(reason);
      return;
    }
    batteryState.heaterTimedWaiting = true;
    jbdTimedRetrySampleMs = batteryState.jbdSampleMs;
    const bool coolDown = ++jbdTimedMissedReplies >= 3;
    jbdTimedRetryAfterMs = millis() + (coolDown ? 60000UL : 500UL);
    if (coolDown) jbdTimedMissedReplies = 0;
    jbdCellQueryNext = false;
    nextJbdQueryMs = millis();
    recordJbdTimedHeaterResult(reason);
    logEvent("warning", (isHouse?"jbd_heater":deviceId), reason);
  }

  bool requestJbdHeater(bool enabled, float startC, float stopC, String &result) {
    if (!enabled) {
      jbdAutomaticHeatCycle = false; // Release hysteresis on Off, on an automatic stop or when readings expire.
      const bool changed = batteryState.heaterTimedRequested || batteryState.heaterCommandPath != JbdHeaterCommandPath::TIMED_E4;
      batteryState.heaterTimedRequested = batteryState.heaterTimedWaiting = false;
      jbdTimedMissedReplies = 0;
      if (jbdTimedHeaterQueued) { jbdTimedHeaterQueued = false; batteryState.heaterTimedPending = false; }
      result = "Timed heater refresh off; the last pulse may continue about 5-7 seconds";
      if (changed) recordJbdTimedHeaterResult(result);
      return true;
    }
    if (!isfinite(startC) || !isfinite(stopC) || startC >= stopC || stopC >= controllerConfig.batteryHeaterMaximumC) {
      result = "Heater temperatures must be start below stop below maximum"; return false;
    }
    if (!jbdTimedHeaterReady(result)) return false;
    if (batteryState.heaterCommandRetrySuppressed) {
      result = "Timed heater refresh suppressed after a failed transaction; reconnect BMS to re-arm"; return false;
    }
    if (jbdHeatTestPhase || jbdHeatTestMustStop) { result = "Heater diagnostic is active"; return false; }
    jbdAutomaticHeatCycle = controllerConfig.batteryHeaterMode==BatteryHeaterMode::AUTOMATIC && // Keep normal cold-weather maintenance independent of charge assistance.
        (jbdAutomaticHeatCycle || jbdPreheatTemperatureC()<=controllerConfig.batteryHeaterStartC); // A charge-only cycle ends when its source or demand disappears.
    const bool changed = !batteryState.heaterTimedRequested;
    batteryState.heaterTimedRequested = true;
    if (changed) { batteryState.heaterTimedLastAckMs = 0; batteryState.heaterTimedWaiting = false; jbdTimedMissedReplies = 0; }
    result = "Timed heating requested; acknowledgement and physical heater readback are separate";
    if (changed) recordJbdTimedHeaterResult(result);
    return true;
  }

  void serviceJbdTimedHeater() {
    const uint32_t now = millis();
    batteryState.heaterTimedWindowOpen = jbdTimedPulseSent && now - batteryState.heaterTimedLastTxMs < JBD_TIMED_HEATER_WINDOW_MS;
    String reason;
    if (batteryState.heaterTimedRequested && !jbdTimedHeaterReady(reason)) {
      batteryState.heaterTimedRequested = false;
      recordJbdTimedHeaterResult(reason);
      logEvent("warning", (isHouse?"jbd_heater":deviceId), reason);
    }
    if (batteryState.heaterTimedPending && !jbdTimedHeaterQueued) {
      if (jbdControlResponse && jbdControlRegister == 0xE4 &&
          jbdControlResponseMs - batteryState.heaterTimedLastTxMs < JBD_TIMED_HEATER_ACK_MS) {
        jbdControlResponse = false;
        batteryState.heaterTimedPending = false;
        batteryState.heaterLastStatus = jbdControlStatus;
        batteryState.heaterLastCommandAcknowledged = jbdControlStatus == 0;
        if (jbdControlStatus == 0) {
          const bool firstAck = !batteryState.heaterTimedLastAckMs;
          batteryState.heaterTimedLastAckMs = jbdControlResponseMs;
          batteryState.heaterEnergyAccepted = true;
          batteryState.heaterEnergyTxMs = batteryState.heaterTimedLastTxMs;
          batteryState.heaterTimedWaiting = false;
          jbdTimedMissedReplies = 0;
          recordJbdTimedHeaterResult(batteryState.heaterTimedRequested ? "Timed E4 pulse acknowledged; physical heater flag is separate" : "Last E4 pulse acknowledged; refresh remains off");
          if (firstAck) logEvent("info", (isHouse?"jbd_heater":deviceId), "Timed E4 pulse acknowledged; heater flag is separate");
        } else {
          batteryState.heaterTimedRequested = batteryState.heaterTimedWaiting = false;
          suppressJbdHeaterRetries(jbdControlStatus);
          recordJbdTimedHeaterResult("E4 rejected; timed refresh stopped until BMS reconnect");
        }
      } else if (now - batteryState.heaterTimedLastTxMs >= JBD_TIMED_HEATER_ACK_MS) {
        deferJbdTimedHeater("Heater reply missed; waiting for newer safe readings before retry");
      }
      return;
    }
    if (packGuard.busy() || !batteryState.heaterTimedRequested || batteryState.heaterCommandRetrySuppressed ||
        jbdConsoleBusy() || jbdHeatTestPhase || jbdHeatTestMustStop) {
      if (jbdTimedHeaterQueued) { jbdTimedHeaterQueued = false; batteryState.heaterTimedPending = false; }
      if (!batteryState.heaterTimedRequested) batteryState.heaterTimedWaiting = false;
      return;
    }
    if (batteryState.heaterTimedWaiting) {
      if (static_cast<int32_t>(now - jbdTimedRetryAfterMs) < 0 ||
          static_cast<int32_t>(batteryState.jbdSampleMs - jbdTimedRetrySampleMs) <= 0) return;
      batteryState.heaterTimedWaiting = false;
    }
    if (!jbdTimedHeaterQueued) {
      if (jbdTimedPulseSent && now - batteryState.heaterTimedLastTxMs < JBD_TIMED_HEATER_REFRESH_MS) return;
      jbdTimedHeaterQueued = batteryState.heaterTimedPending = true;
      jbdTimedHeaterQueuedMs = now;
      return; // Reserve the wire before waiting for outstanding normal reads.
    }
    portENTER_CRITICAL(&jbdConsoleMux);
    const uint32_t lastWrite = jbdWireLastTxMs, lastRead = jbdConsoleLastRxMs;
    const uint8_t pendingReads = jbdWirePendingReads;
    portEXIT_CRITICAL(&jbdConsoleMux);
    const bool settled = now - jbdTimedHeaterQueuedMs >= 200UL && now - lastWrite >= 300UL &&
        now - lastRead >= 200UL && (!pendingReads || now - lastWrite >= 1000UL);
    if (!settled) {
      if (now - jbdTimedHeaterQueuedMs >= 1500UL) {
        deferJbdTimedHeater("Battery replies remained busy; waiting for newer safe readings before retry");
      }
      return;
    }
    jbdTimedHeaterQueued = false;
    const uint8_t payload[] = {0x18, 0x81};
    jbdControlResponse = false;
    batteryState.heaterLastCommand = 0xE4;
    batteryState.heaterLastStatus = 0xFF;
    batteryState.heaterLastCommandAcknowledged = false;
    if (!sendJbdPayload(0x5A, 0xE4, payload, sizeof(payload))) {
      deferJbdTimedHeater("Heater write unavailable; waiting for newer safe readings before retry");
      return;
    }
    jbdTimedPulseSent = true;
    batteryState.heaterTimedLastTxMs = now;
    batteryState.heaterTimedWindowOpen = batteryState.heaterTimedPending = true;
    nextJbdQueryMs = now + 300UL;
  }

  float batteryHeaterEstimatedPowerW() {
    if (!batteryState.jbdFresh() || !batteryState.hardwareIdLive) return NAN; // No current estimate for a missing pack.
    const uint32_t now=millis(); // Apply the battery's actual pulse window, including the last seconds after release.
    const bool timed=batteryState.heaterEnergyAccepted && now-batteryState.heaterEnergyTxMs<JBD_TIMED_HEATER_WINDOW_MS; // An unanswered request cannot extend heat.
    if(timed || (batteryState.heaterStateKnown && batteryState.heaterOn))return batteryState.heaterDraw.watts(now); // Require the observed increase as well as an active window.
    return batteryState.heaterStateKnown ? 0.0f : NAN; // Mark known inactivity separately from missing evidence.
  }

  void reportJbdHeaterDiagnostic(const String &message, bool acknowledged, bool changed) {
    batteryState.heaterLastCommand = jbdHeatVendorTest ? 0xE4 : 0xFC;
    batteryState.heaterLastStatus = jbdHeatTestStatus;
    batteryState.heaterLastCommandAcknowledged = acknowledged;
    batteryState.heaterLastCommandVerified = acknowledged && changed;
    batteryState.heaterControlSampleMs = millis();
    strlcpy(batteryState.heaterControlResult, message.c_str(), sizeof(batteryState.heaterControlResult));
    // A diagnostic acknowledgement must not unlock the production thermostat.
    logEvent(acknowledged ? "info" : "warning", (isHouse?"jbd_heater_test":deviceId), message);
  }

  bool queueJbdHeaterDiagnostic(const String &command) {
    if (batteryState.heaterTimedRequested || batteryState.heaterTimedPending || batteryState.heaterTimedWindowOpen) return false;
    if (packGuard.busy()||jbdConsoleBusy()) return false;
    const bool stop = command == "jbd heater stop";
    // Explicit commissioning action only. The operator must be present to
    // remove the charger and observe the result. These diagnostic transactions
    // remain separate from owner-approved timed production refresh control.
    const bool pair = command == "jbd heater vendor pair supervised";
    const bool vendor = pair || command == "jbd heater vendor supervised";
    int startC = 0, stopC = 0; char extra = 0;
    const bool test = sscanf(command.c_str(), "jbd heater test %d %d %c", &startC, &stopC, &extra) == 2;
    if (!stop && !test && !vendor) return false;
    String error;
    if (!batteryState.jbdFresh() || !batteryState.hardwareIdLive || !jbdWrite ||
        strcmp(batteryState.hardwareId, jbdHardwareId) ||
        batteryState.softwareVersion != jbdSoftwareVersion)
      error = "Heater test requires fresh configured BMS identity and telemetry";
    else if (jbdHeatVendorTest && jbdHeatTestPhase)
      error = "Supervised E4 observation active; no software stop has been established";
    else if (!stop && (jbdHeatTestPhase || jbdHeatTestMustStop)) error = "Heater test already active";
    else if (vendor && (strcmp(batteryState.hardwareId, VERIFIED_JBD_HARDWARE_ID) ||
        batteryState.softwareVersion != 98 || !batteryState.heaterStateKnown || batteryState.heaterOn ||
        !batteryState.temperaturesFresh() || !isfinite(batteryState.maximumTemperatureC()) ||
        batteryState.maximumTemperatureC() >= min(15.0f, controllerConfig.batteryHeaterMaximumC) ||
        !batteryState.jbdCurrentA.fresh(BATTERY_STALE_MS) ||
        !isfinite(batteryState.jbdCurrentA.value) || batteryState.jbdCurrentA.value <= 0 || batteryState.protectionFlags))
      error = "E4 test requires the commissioned BMS, heater off, fresh cool temperatures, charging and no faults";
    else if (test && (!jbdHeatTestStopAccepted || millis() - jbdHeatTestStopAcceptedMs > 60000UL))
      error = "Send jbd heater stop first; require its acknowledgement and fresh off readback";
    else if (test && (startC < -20 || startC >= stopC || stopC > 15 ||
        !batteryState.temperaturesFresh() || !isfinite(batteryState.maximumTemperatureC()) ||
        batteryState.maximumTemperatureC() >= startC ||
        stopC > controllerConfig.batteryHeaterMaximumC || batteryState.protectionFlags))
      error = "Heater test needs safe fresh temperatures, no faults and start < stop <= 15 C";
    if (error.length()) {
      recordJbdHeaterPreconditionFailure(error);
      logEvent("warning", (isHouse?"jbd_heater_test":deviceId), error);
      return false;
    }
    jbdHeatTestStart = !stop;
    jbdHeatVendorTest = vendor;
    jbdHeatVendorSeenOn = false;
    jbdHeatVendorAttentionReported = false;
    jbdHeatVendorRemaining = vendor ? (pair ? 2 : 1) : 0;
    jbdHeatVendorSent = 0;
    jbdHeatVendorRepeatAtMs = 0;
    jbdHeatTestStartC = static_cast<int8_t>(startC);
    jbdHeatTestStopC = static_cast<int8_t>(stopC);
    jbdHeatTestStopAccepted = false;
    jbdHeatTestStopRetries = 0;
    jbdHeatTestPhase = 1;
    strlcpy(batteryState.heaterControlResult, vendor ?
        (pair ? "Supervised E4 pair queued; no software stop established" : "Supervised E4 test queued; no software stop established") :
        (stop ? "Diagnostic stop queued" : "20-second heater test queued"), sizeof(batteryState.heaterControlResult));
    batteryState.heaterLastCommandAcknowledged = false;
    batteryState.heaterLastCommandVerified = false;
    return true;
  }

  void serviceJbdHeaterDiagnostic() {
    if (!jbdHeatTestPhase && !jbdHeatTestMustStop) return;
    const uint32_t now = millis();
    if (!batteryState.jbdConnected || !jbdWrite || !batteryState.hardwareIdLive) {
      if (jbdHeatTestPhase) {
        jbdHeatTestStatus = 0xFF;
        reportJbdHeaterDiagnostic(jbdHeatVendorTest ?
            "E4 test lost BLE; inspect heater physically; no software stop established" :
            "Heater test lost BLE; stop pending if a start was transmitted", false, false);
      }
      jbdHeatTestStopAccepted = false;
      jbdHeatTestPhase = 0;
      jbdHeatVendorTest = false;
      return; // Preserve stop obligation; on reconnect, never repeat a start.
    }
    if (strcmp(batteryState.hardwareId, jbdHardwareId) ||
        batteryState.softwareVersion != jbdSoftwareVersion) return;
    if (jbdHeatVendorTest && jbdHeatTestPhase == 6) {
      // This explicit supervised experiment stays on the existing BLE owner.
      // It never becomes a heartbeat, autonomous retry or production thermostat.
      const bool safe = batteryState.jbdFresh() && batteryState.temperaturesFresh() &&
          !batteryState.protectionFlags && isfinite(batteryState.maximumTemperatureC()) &&
          batteryState.maximumTemperatureC() < min(15.0f, controllerConfig.batteryHeaterMaximumC) &&
          batteryState.jbdCurrentA.fresh(BATTERY_STALE_MS) &&
          isfinite(batteryState.jbdCurrentA.value) && batteryState.jbdCurrentA.value > 0;
      const bool expired = static_cast<int32_t>(now - (jbdHeatVendorRepeatAtMs + 1500UL)) >= 0;
      if (!safe || expired) {
        jbdHeatVendorRemaining = 0;
        reportJbdHeaterDiagnostic("E4 second command cancelled: timing or battery readings changed", jbdHeatTestAck, false);
        jbdHeatTestSample = batteryState.heaterSampleMs;
        jbdHeatTestPhase = 5;
        return;
      }
      if (static_cast<int32_t>(now - jbdHeatVendorRepeatAtMs) < 0) return;
      if (!batteryState.jbdSampleMs || now - batteryState.jbdSampleMs > 1500UL) {
        jbdCellQueryNext = false;
        nextJbdQueryMs = now;
        return; // Require a recent basic frame before the second transmission.
      }
      jbdHeatTestPhase = 1;
      return;
    }
    if (jbdHeatVendorTest && jbdHeatTestPhase == 5) {
      const bool fresh = batteryState.jbdFresh() && batteryState.heaterStateKnown &&
          batteryState.heaterSampleMs != jbdHeatTestSample;
      if (fresh) {
        jbdHeatTestSample = batteryState.heaterSampleMs;
        if (batteryState.heaterOn && !jbdHeatVendorSeenOn) {
          jbdHeatVendorSeenOn = true;
          reportJbdHeaterDiagnostic("E4 heater flag ON observed; physical supervision required, no verified stop", jbdHeatTestAck, true);
        } else if (!batteryState.heaterOn && jbdHeatVendorSeenOn) {
          reportJbdHeaterDiagnostic("E4 heater flag OFF transition observed; no software Stop was sent", jbdHeatTestAck, false);
          jbdHeatTestPhase = 0;
          jbdHeatVendorTest = false;
          return;
        }
      }
      const bool expired = static_cast<int32_t>(now - jbdHeatTestEndMs) >= 0;
      if (expired && fresh && !batteryState.heaterOn && !jbdHeatVendorSeenOn) {
        reportJbdHeaterDiagnostic("E4 observation complete; heater flag stayed OFF; current response not evaluated", jbdHeatTestAck, false);
        jbdHeatTestPhase = 0;
        jbdHeatVendorTest = false;
        return;
      }
      const bool attention = !batteryState.jbdFresh() || !batteryState.temperaturesFresh() ||
          batteryState.protectionFlags || !isfinite(batteryState.maximumTemperatureC()) ||
          batteryState.maximumTemperatureC() >= min(15.0f, controllerConfig.batteryHeaterMaximumC);
      if ((expired || attention) && !jbdHeatVendorAttentionReported) {
        jbdHeatVendorAttentionReported = true;
        reportJbdHeaterDiagnostic("End supervised E4 test physically; timer is NOT an actuator shutoff", jbdHeatTestAck, false);
        logEvent("critical", (isHouse?"jbd_heater_test":deviceId), "E4 has no established software stop; operator attention required");
      }
      return; // Observation only: never retry E4 or substitute a guessed Stop.
    }
    if (jbdHeatTestMustStop && (!jbdHeatTestPhase ||
        static_cast<int32_t>(now - jbdHeatTestEndMs) >= 0 ||
        !batteryState.temperaturesFresh() || batteryState.protectionFlags ||
        batteryState.maximumTemperatureC() >= jbdHeatTestStopC)) {
      if (jbdHeatTestStart || !jbdHeatTestPhase) {
        jbdHeatTestStart = false;
        jbdHeatTestPhase = 1;
      }
    }
    if (jbdHeatTestPhase == 1) {
      if (jbdHeatTestStart && (!batteryState.jbdFresh() || !batteryState.temperaturesFresh() ||
          !isfinite(batteryState.maximumTemperatureC()) || batteryState.protectionFlags ||
          (jbdHeatVendorTest ? (strcmp(batteryState.hardwareId, VERIFIED_JBD_HARDWARE_ID) ||
            batteryState.softwareVersion != 98 || !batteryState.heaterStateKnown || (!jbdHeatVendorSent && batteryState.heaterOn) ||
            !batteryState.jbdCurrentA.fresh(BATTERY_STALE_MS) ||
            !isfinite(batteryState.jbdCurrentA.value) || batteryState.jbdCurrentA.value <= 0 ||
            batteryState.maximumTemperatureC() >= min(15.0f, controllerConfig.batteryHeaterMaximumC)) :
            batteryState.maximumTemperatureC() >= jbdHeatTestStartC))) {
        jbdHeatTestStatus = 0xFF;
        reportJbdHeaterDiagnostic("Start cancelled: battery readings changed before transmission", false, false);
        jbdHeatTestPhase = 0;
        jbdHeatVendorTest = false;
        return;
      }
      if (jbdHeatVendorTest) {
        if (!jbdHeatVendorRemaining || jbdHeatVendorSent >= 2) {
          jbdHeatTestSample = batteryState.heaterSampleMs;
          jbdHeatTestPhase = 5;
          return;
        }
        if (jbdHeatVendorSent && (static_cast<int32_t>(now - (jbdHeatVendorRepeatAtMs + 1500UL)) >= 0 ||
            !batteryState.jbdSampleMs || now - batteryState.jbdSampleMs > 1500UL)) {
          jbdHeatVendorRemaining = 0;
          reportJbdHeaterDiagnostic("E4 second command cancelled before transmission: timing or freshness changed", jbdHeatTestAck, false);
          jbdHeatTestSample = batteryState.heaterSampleMs;
          jbdHeatTestPhase = 5;
          return;
        }
        // Exact JBDTools heating-film test frame: DD 5A E4 02 18 81 FE 81 77.
        const uint8_t vendorPayload[2] = {0x18, 0x81};
        --jbdHeatVendorRemaining; // Consume the attempt before transmission; never retry a missing ACK.
        jbdControlResponse = false;
        jbdHeatTestAck = false; jbdHeatTestStatus = 0xFF;
        jbdHeatTestPriorOn = batteryState.heaterOn;
        if (!sendJbdPayload(0x5A, 0xE4, vendorPayload, sizeof(vendorPayload))) {
          reportJbdHeaterDiagnostic("E4 transport write failed; test not retried", false, false);
          jbdHeatTestPhase = 0; jbdHeatVendorTest = false;
          return;
        }
        ++jbdHeatVendorSent;
        jbdHeatVendorRepeatAtMs = now + 3000UL;
        logEvent("warning", (isHouse?"jbd_heater_test":deviceId), String("TX E4 18 81 #") + String(static_cast<unsigned int>(jbdHeatVendorSent)) + "; supervised test, no software stop established");
        jbdHeatTestEndMs = now + 20000UL; // Observation window, NOT a heater timer.
        jbdHeatTestDeadline = now + 1500UL;
        jbdHeatTestPhase = 2;
        return;
      }
      const uint8_t payload[5] = {static_cast<uint8_t>(jbdHeatTestStart ? 1 : 2), 0, 0,
          static_cast<uint8_t>(jbdHeatTestStart ? jbdHeatTestStartC : 0),
          static_cast<uint8_t>(jbdHeatTestStart ? jbdHeatTestStopC : 0)};
      jbdControlResponse = false;
      jbdHeatTestAck = false; jbdHeatTestStatus = 0xFF;
      jbdHeatTestPriorOn = batteryState.heaterOn;
      if (jbdHeatTestStart) {
        jbdHeatTestMustStop = true;
        jbdHeatTestEndMs = now + 20000UL;
      }
      if (!sendJbdPayload(0x5A, 0xFC, payload, sizeof(payload))) {
        reportJbdHeaterDiagnostic("Diagnostic FC write failed; no acknowledgement", false, false);
        jbdHeatTestPhase = 0;
        return;
      }
      logEvent("info", (isHouse?"jbd_heater_test":deviceId), String("TX FC ") + (jbdHeatTestStart ? "START " : "STOP ") +
          String(payload[3]) + "/" + String(payload[4]) + " C");
      jbdHeatTestDeadline = now + 1500UL;
      jbdHeatTestPhase = 2;
      return;
    }
    if (jbdHeatTestPhase == 2) {
      if (jbdControlResponse && jbdControlRegister == (jbdHeatVendorTest ? 0xE4 : 0xFC)) {
        jbdHeatTestStatus = jbdControlStatus;
        jbdHeatTestAck = jbdHeatTestStatus == 0;
        jbdControlResponse = false;
        logEvent("info", (isHouse?"jbd_heater_test":deviceId), String(jbdHeatVendorTest ? "RX E4 status=0x" : "RX FC status=0x") + String(jbdHeatTestStatus, HEX));
      } else if (static_cast<int32_t>(now - jbdHeatTestDeadline) < 0) return;
      jbdHeatTestSample = batteryState.heaterSampleMs;
      jbdCellQueryNext = false; nextJbdQueryMs = now;
      if (jbdHeatVendorTest && jbdHeatTestAck && jbdHeatVendorRemaining) {
        jbdHeatTestPhase = 6;
        return; // Only an acknowledged first command can schedule the explicit pair's second.
      }
      if (jbdHeatVendorTest) jbdHeatVendorRemaining = 0;
      jbdHeatTestDeadline = now + 5000UL;
      jbdHeatTestPhase = 3;
      return;
    }
    if (jbdHeatTestPhase == 3) {
      const bool fresh = batteryState.heaterStateKnown && batteryState.heaterSampleMs != jbdHeatTestSample;
      const bool matches = fresh && batteryState.heaterOn == jbdHeatTestStart;
      if (!matches && static_cast<int32_t>(now - jbdHeatTestDeadline) < 0) return;
      const String message = String(jbdHeatVendorTest ? "E4 " : "FC ") + (jbdHeatTestStart ? "start" : "stop") +
          " status=0x" + String(jbdHeatTestStatus, HEX) + " fresh=" + (fresh ? "yes" : "no") +
          " heater=" + (fresh ? (batteryState.heaterOn ? "on" : "off") : "unknown");
      reportJbdHeaterDiagnostic(message, jbdHeatTestAck, matches && jbdHeatTestPriorOn != jbdHeatTestStart);
      if (jbdHeatVendorTest) {
        jbdHeatVendorSeenOn = matches;
        jbdHeatTestSample = batteryState.heaterSampleMs;
        jbdHeatTestPhase = 5;
        return; // Keep observing; E4 does not unlock the rejected FC Stop path.
      }
      if (jbdHeatTestStart) {
        if (jbdHeatTestAck && matches) jbdHeatTestPhase = 4;
        else { jbdHeatTestStart = false; jbdHeatTestPhase = 1; }
      } else {
        jbdHeatTestStopAccepted = jbdHeatTestAck && matches;
        jbdHeatTestStopAcceptedMs = now;
        if (jbdHeatTestMustStop && !jbdHeatTestStopAccepted && jbdHeatTestStatus == 0xFF && jbdHeatTestStopRetries++ == 0) {
          jbdHeatTestPhase = 1; // One retry only for a missing stop response, never a rejection.
        } else {
          if (jbdHeatTestMustStop && !jbdHeatTestStopAccepted)
            logEvent("critical", (isHouse?"jbd_heater_test":deviceId), "Heater stop NOT confirmed; inspect battery immediately");
          jbdHeatTestMustStop = false;
          jbdHeatTestPhase = 0;
        }
      }
    }
  }
}; // End one independent JBD session.

static JbdSession houseJbd(batteryState,jbdBluetoothSignal,true); // Preserve the installed automation measurements and diagnostic console.
struct JbdPeer { // Allocate per active link rather than reserving permanent product slots.
  BatteryState readings; // Cell, thermal, protection and switch feedback belong to one peer.
  RadioSignal signal; // Never reuse the house signal for an independent pack.
  JbdSession link{readings,signal,false}; // Retain the callback target for the lifetime of the BLE client.
  bool retiring=false; // A changed registry entry must release its old callbacks before reuse.
}; // End peer storage.
struct JbdFleet { // One control-task owner coordinates all asynchronous battery links.
  static constexpr size_t capacity=CONFIG_BT_NIMBLE_MAX_CONNECTIONS; // Match the actual host library used for this build.
  static_assert(capacity>=9 && CONFIG_BT_CTRL_BLE_MAX_ACT>=10 && CONFIG_BT_CTRL_BLE_MAX_ACT_EFF>=10,"Nine central connections and one passive scan require matching stack and controller capacities"); // Zero links would prevent battery monitoring.
  std::array<JbdPeer *,capacity> peers{}; // Only pointers are reserved before equipment is configured.
  uint32_t allocationFailures=0; // Show memory-limited enrollment separately from a peer that never advertised.
  size_t cursor=0; // Continue after the last admitted record when a radio slot frees up.
  uint32_t nextSync=0; // Do not enumerate the complete device registry on every control pass.
  struct Reading { // Last observed values outside a live session are for display only.
    char id[sizeof(ModularDeviceRecord::id)]{},address[18]{}; // Compare the saved peer as well as its short ID.
    float volts=NAN,soc=NAN; uint32_t stamp=0; // Keep only a bounded summary while another pack is using the radio.
  }; // End last measurement.
  std::vector<Reading> previous; // Historical samples on SD remain independent of this short display cache.
  template<class F> void each(F fn) { // Keep the same service path for house and other packs.
    fn(houseJbd); // The house is always serviced before optional links.
    for (auto *p:peers) if (p && p->link.deviceId[0] && !p->retiring) fn(p->link); // Skip unused or retired callback owners.
  } // End active pack enumeration.
  JbdSession *session(const char *id) { // Resolve a command or reading against the current registration.
    const auto *d=id && *id ? findModularDevice(id) : nullptr; // A removed battery immediately loses its command path.
    if (!d || d->family!=ModularDeviceFamily::JBD_BATTERY || !d->enabled) return nullptr; // No fallback to a different battery.
    if (!strcmp(id,"jbd")) return houseJbd.matches(d) && !houseJbd.jbdConnectionRefreshRequested ? &houseJbd : nullptr; // Refuse stale house registration.
    for (auto *p:peers) if (p && !p->retiring && !p->link.jbdConnectionRefreshRequested && p->link.matches(d)) return &p->link; // Check both saved and connected identity.
    return nullptr; // The pack is waiting for radio capacity.
  } // End registry-based session lookup.
  const Reading *last(const ModularDeviceRecord &d) const { // Only a previous reading of the same physical battery is meaningful.
    for (const auto &r:previous) if (!strcmp(r.id,d.id) && !strcasecmp(r.address,d.address)) return &r; // A replacement starts blank.
    return nullptr; // There is no sample for this device.
  } // End last-observation lookup.
  void remember(JbdPeer &peer) { // Preserve a dated voltage and level during a normal rotation.
    const auto &b=peer.readings; if (!b.jbdSampleMs) return; // Never fabricate readings for an unseen peer.
    Reading r; strlcpy(r.id,peer.link.deviceId,sizeof(r.id)); strlcpy(r.address,peer.link.jbdMac,sizeof(r.address)); // Bind the sample to the source.
    r.stamp=b.jbdSampleMs; r.volts=b.jbdVoltageV.value; r.soc=b.jbdSocPct.value; // Retain the actual measurement time.
    for (auto &entry:previous) if (!strcmp(entry.id,r.id)) { entry=r; return; } // Bound storage to one observation per registration.
    previous.push_back(r); // Grow only when this pack needs a turn on a shared connection.
  } // End rotation retention.
  void retire(JbdPeer &p) { // The transport owner retires the connection before reusing any decoder state.
    auto &link=p.link; p.retiring=true; link.requestJbdConnectionRefresh(); // Invalidate all late notifications immediately.
    if (link.jbdConnectPhase.load()!=JbdSession::JbdConnectPhase::Opening) link.serviceJbdBms(false); // Consume a completed obsolete discovery without publishing it.
    if (link.jbdConnectionRefreshRequested || (link.jbdClient && link.jbdClient->isConnected())) return; // Wait for the actual disconnect callback.
    link.assign(nullptr); p.retiring=false; // Only an idle session can be selected again.
  } // End release.
  bool opening() { // A NimBLE connection procedure and service enumeration must complete before starting the next.
    if (houseJbd.jbdConnectPhase.load()!=JbdSession::JbdConnectPhase::Idle) return true; // Include pending discovery publication.
    for (auto *p:peers) if (p && p->link.jbdConnectPhase.load()!=JbdSession::JbdConnectPhase::Idle) return true; // Retiring workers still own the radio.
    return false; // No active discovery.
  } // End shared-radio ownership.
  void sync() { // Called only by the control task with the registered device list stable.
    const auto now=millis(); const auto *house=findModularDevice("jbd"); // Resolve the installed house assignment explicitly.
    if (house && (!house->used || !house->enabled || house->family!=ModularDeviceFamily::JBD_BATTERY)) house=nullptr; // A disabled battery owns no connection.
    if ((house && !houseJbd.matches(house)) || (!house && houseJbd.deviceId[0])) houseJbd.requestJbdConnectionRefresh(); // Check edits made through either settings path.
    for (auto *p:peers) if (p && p->link.deviceId[0] && !p->retiring && !p->link.matches(findModularDevice(p->link.deviceId))) { // Stop service even if a scan delays closing this client.
      p->link.requestJbdConnectionRefresh(); p->retiring=true; nextSync=0; // Prevent any timed heat, write or advertisement for the old assignment.
    } // Keep the retiring client alive while its callbacks finish.
    if (bleScannerActive()) return; // The scanner can only read stable copied identities.
    if (houseJbd.jbdConnectionRefreshRequested) { // A new address must never inherit the old pack's command state.
      houseJbd.serviceJbdBms(false); // Do not start a new link while clearing a former one.
      if (houseJbd.jbdConnectionRefreshRequested || (houseJbd.jbdClient && houseJbd.jbdClient->isConnected())) return; // A connection worker may still be finishing.
      houseJbd.assign(house); nextSync=0; // Rebind only after transport release.
    } // End house refresh.
    if (nextSync && static_cast<int32_t>(now-nextSync)<0) return; // Limit optional registry reconciliation to twice a second.
    nextSync=now+500U; // Independent of the fast packet and protection service.
    bool victron=false; size_t waiting=0, active=0; // Only private solar service consumes a connection. Broadcast shunts never do.
    for (const auto &d:modularDevices) if (d.used && d.enabled) { // Discover actual equipment, including added or disabled packs.
      if (d.family==ModularDeviceFamily::VICTRON_SMARTSOLAR && d.transport==ModularDeviceTransport::BLUETOOTH_LE && d.pairingPin[0]) victron=true; // Reserve one command link across all chargers.
      if (d.family==ModularDeviceFamily::JBD_BATTERY && strcmp(d.id,"jbd")) ++waiting; // Count only additional packs.
    } // End admission census.
    const size_t reserved=size_t(bool(house))+size_t(victron)+size_t(renogyNeedsLink()); // The PUH uses a shared slot only when a peer is present.
    const size_t available=capacity>reserved?capacity-reserved:0U; // Rotate additional batteries without displacing the house pack.
    for (auto it=previous.begin();it!=previous.end();) { // Remove display cache entries for removed, disabled or replaced equipment.
      const auto *d=findModularDevice(it->id); if (!d || !d->enabled || d->family!=ModularDeviceFamily::JBD_BATTERY || strcasecmp(d->address,it->address)) it=previous.erase(it); else ++it; // Keep historical logs separate.
    } // End stale identity cleanup.
    JbdPeer *oldest=nullptr; // Rotate at most one excess pack during each reconciliation.
    for (auto *p:peers) if (p && p->link.deviceId[0]) { // Existing sessions take precedence over opening new ones.
      auto &l=p->link; // Work on the same object that receives notifications.
      if (p->retiring || !l.matches(findModularDevice(l.deviceId))) { retire(*p); if (p->retiring) return; continue; } // Remove stale credentials or a changed peer first.
      ++active; // This registered battery is already scheduled.
      if (l.jbdConnectionPending() || l.packGuard.busy() || l.packGuard.holding || l.batteryState.heaterTimedRequested || l.jbdTimedHeaterBusy()) continue; // Never rotate an active protection or pending command.
      if (!oldest || now-l.assignedAt>now-oldest->link.assignedAt) oldest=p; // Give every unpinned peer a turn.
    } // End live identity validation.
    if (oldest && (active>available || (active==available && waiting>active && now-oldest->link.assignedAt >= (oldest->readings.cellsFresh() && oldest->readings.hardwareIdLive ? 5000U : 20000U)))) { // Prefer a complete sample but skip unreachable peers.
      remember(*oldest); retire(*oldest); return; // Release before allocating a new transport.
    } // End bounded rotation.
    if (waiting<=active || active>=available) return; // Already serving the configured set.
    const size_t count=modularDevices.size(); // The registry may grow or shrink between scheduling rounds.
    for (size_t visited=0;visited<count && active<available;++visited) { // Admit every waiting record that fits the radio.
      cursor%=count; const auto &d=modularDevices[cursor++]; // Preserve round-robin position across retries.
      if (!d.used || !d.enabled || d.family!=ModularDeviceFamily::JBD_BATTERY || !strcmp(d.id,"jbd") || session(d.id)) continue; // Never map the primary twice.
      for (auto &p:peers) { // Reuse a free callback target before growing the session pool.
        if (!p) { p=new(std::nothrow) JbdPeer; if (!p) { ++allocationFailures; return; } } // A failed allocation leaves the pack waiting and retries on a later pass.
        if (p->retiring || p->link.deviceId[0]) continue; // Busy sessions retain their own packet buffers.
        p->link.assign(&d); ++active; break; // Connection starts only on the matching advertisement.
      } // End session assignment.
    } // End fair admission.
  } // End registry synchronization.
}; // End JBD fleet.
static JbdFleet jbdFleet; // One controller-owned coordinator per physical radio.
void prepareJbdConsoleMemory(){houseJbd.prepareJbdConsoleMemory();} // The existing maintenance console is scoped to the house pack.
void beginJbdBms(){houseJbd.beginJbdBms();jbdFleet.sync();} // Bind the restored installation after the SD registry is ready.
void requestJbdConnectionRefresh(){houseJbd.requestJbdConnectionRefresh();} // Legacy house edits never target an auxiliary battery.
void markJbdDiscoveryStarted(){jbdFleet.each([](JbdSession &p){p.markJbdDiscoveryStarted();});} // Each pack reports its own discovery age.
void handleJbdAdvertisement(BLEAdvertisedDevice &device){jbdFleet.each([&](JbdSession &p){p.handleJbdAdvertisement(device);});} // Each copied address must match.
bool jbdConnectionPending(){bool busy=jbdFleet.opening();jbdFleet.each([&](JbdSession &p){busy|=p.jbdConnectionPending();});return busy;} // Block a competing scan only until outstanding connections finish.
void serviceJbdBms(){ // Keep already connected packs polling while a new client connects in the background.
  jbdFleet.sync(); // Apply saved configuration before issuing new requests.
  jbdFleet.each([](JbdSession &p){if(!p.jbdConnectionRefreshRequested)p.serviceJbdBms(!jbdFleet.opening()&&!renogyOpening());}); // Existing batteries continue protection and polling throughout a radio open.
} // End radio service.
void serviceJbdChargeGuard(){jbdFleet.each([](JbdSession &p){if(!p.jbdConnectionRefreshRequested)p.serviceJbdChargeGuard();});} // Protect each matching pack independently.
bool jbdOvervoltageHolding(){bool held=false;jbdFleet.each([&](JbdSession &p){held|=p.jbdOvervoltageHolding();});return held;} // One genuine pack trip inhibits the common charging circuit.
String jbdOvervoltageJson(){return houseJbd.jbdOvervoltageJson();} // Keep the existing API scoped to its original house battery.
String jbdConnectionDiagnosticsJson(){ // Expose observed battery connections next to this image's configured limits.
  auto state=houseJbd.jbdConnectionDiagnosticsJson(); // Retain the existing house timing fields for installed tools.
  if (!state.endsWith("}")) return "{}"; // Never emit a partial object if the diagnostic allocation failed.
  size_t configured=0,assigned=0,connected=0,fresh=0; // Separate the saved equipment list from current measurements.
  for (const auto &d:modularDevices) { // Count each enabled battery once even when all radio slots are occupied.
    if (!d.used || !d.enabled || d.family!=ModularDeviceFamily::JBD_BATTERY) continue; // Passive advertisements do not consume a dedicated pack connection.
    ++configured; // Include batteries awaiting their next turn on the radio.
    const auto *p=jbdFleet.session(d.id); // Exclude replaced and retiring identities.
    if (!p) continue; // An unassigned peer cannot contribute current evidence.
    ++assigned; // Track allocation separately from a successful connection.
    if (p->batteryState.jbdConnected) ++connected; // Count established links even before the first reading.
    if (p->batteryState.jbdFresh()) ++fresh; // Count telemetry only inside the normal freshness window.
  } // End the bounded registry pass.
  state.remove(state.length()-1); // Extend the original diagnostics in place.
  state+=String(",\"link_capacity\":")+JbdFleet::capacity+",\"activity_capacity\":"+CONFIG_BT_CTRL_BLE_MAX_ACT_EFF; // Report both build limits.
  state+=String(",\"packs_configured\":")+configured+",\"packs_assigned\":"+assigned+",\"packs_waiting\":"+(configured-assigned); // Show pending pack selection.
  state+=String(",\"packs_connected\":")+connected+",\"packs_fresh\":"+fresh+",\"pack_allocation_failures\":"+jbdFleet.allocationFailures+"}"; // Expose live proof without addresses or credentials.
  return state; // The existing health route owns delivery.
} // End the shared Bluetooth diagnostics.
bool queueJbdConsoleTransaction(const String &command){return houseJbd.queueJbdConsoleTransaction(command);} // The diagnostic console retains its original identity checks.
void serviceJbdConsole(){houseJbd.serviceJbdConsole();} // Additional packs never receive raw diagnostic writes.
String jbdConsoleDiagnosticsJson(bool includeTrace){return houseJbd.jbdConsoleDiagnosticsJson(includeTrace);} // Return only house console traffic.
void serviceJbdTimedHeater(){jbdFleet.each([](JbdSession &p){if(!p.jbdConnectionRefreshRequested)p.serviceJbdTimedHeater();});} // Only a requested pack refreshes its pulses.
void serviceJbdHeaterDiagnostic(){houseJbd.serviceJbdHeaterDiagnostic();} // Preserve the existing diagnostic owner.
bool queueJbdHeaterDiagnostic(const String &command){return houseJbd.queueJbdHeaterDiagnostic(command);} // Keep commissioning operations on the existing house channel.
float jbdPreheatTemperatureC(){return houseJbd.jbdPreheatTemperatureC();} // House comfort heat uses the original two cell probes.
bool BatteryState::timedHeatAccepted(uint32_t now) const { // Scope the reply to this pack and to the active request.
  return jbdFresh() && hardwareIdLive && heaterTimedRequested && heaterTimedLastAckMs && !heaterTimedWaiting && // Starting and retrying are distinct from an acknowledgement.
      heaterEnergyAccepted && now-heaterEnergyTxMs<JbdSession::JBD_TIMED_HEATER_WINDOW_MS; // An unanswered renewal cannot extend a previous reply.
} // A positive heater flag remains separate.
const char *automaticHeaterStopReason(){return houseJbd.automaticHeaterStopReason();} // Never use another battery to stop a house cycle.
float batteryHeaterEstimatedPowerW(){ // Count only confirmed pack identities in the combined estimate.
  float watts=0; bool observed=false,missing=false; // An unquantified active heater cannot be covered by an idle peer.
  jbdFleet.each([&](JbdSession &p){ // Use separate heater evidence from each connected pack.
    if (!p.deviceId[0] || p.jbdConnectionRefreshRequested) return; // Ignore detached assignments.
    const float sample=p.batteryHeaterEstimatedPowerW(); // Keep a missing pack from erasing another pack's known consumption.
    if (isfinite(sample)) { watts+=sample; observed=true; } else missing=true; // Preserve gaps rather than summing only idle packs.
  }); // Account for each active session once.
  return observed&&!missing?watts:NAN; // Keep uncertain intervals out of total energy.
} // Include only confirmed active heaters.
bool requestJbdFets(bool charge,bool discharge,String &error){return houseJbd.requestJbdFets(charge,discharge,error);} // Legacy house command remains address-bound.
bool requestJbdHeater(bool enabled,float startC,float stopC,String &error){return houseJbd.requestJbdHeater(enabled,startC,stopC,error);} // House automation retains its configured policy.
const BatteryState *jbdReadingFor(const char *id){auto *link=jbdFleet.session(id);return link?&link->batteryState:nullptr;} // Device-level data never fall back to house readings.
JbdPackView jbdPackView(const char *id) { // Snapshot one resolved session without exposing a Bluetooth client to other modules.
  JbdPackView view; // Empty fields correspond to a registered pack waiting for a session.
  if (auto *p=jbdFleet.session(id)) { // The live address and saved identity must match the registry.
    view.sample=&p->batteryState; view.lastMs=view.sample->jbdSampleMs; // Keep ages specific to the selected battery.
    view.heaterW=p->batteryHeaterEstimatedPowerW(); view.preheatC=p->jbdPreheatTemperatureC(); // Read local heater evidence.
    view.canControl=p->jbdConsoleIdentityReady() && p->batteryState.heaterProtocolSupported && p->batteryState.softwareVersion==98; // Only the verified command profile permits writes.
    view.holding=p->jbdOvervoltageHolding(); // Report the guard associated with this pack.
  } // Never reuse another pack's data when a session isn't available.
  const auto *record=findModularDevice(id); // Check both saved identity and address before showing past values.
  if (!view.lastMs && record && record->enabled) if (const auto *past=jbdFleet.last(*record)) { // Rotated observations are historical only.
    view.lastMs=past->stamp; view.lastVolts=past->volts; view.lastSoc=past->soc; // No status, cells or controls are synthesized.
  } // Preserve explicit absence for packs without any observation.
  return view; // Caller consumes the view within the serialized state read.
} // End of the measurement boundary.

bool requestRegisteredJbdSwitch(const String &id,const String &operation,const String &value,String &message) { // Route an operator request without any implicit battery fallback.
  auto *p=jbdFleet.session(id.c_str()); // Resolve the current enabled record before examining its switches.
  if (!p) { message="Waiting for the selected battery"; return false; } // Refuse removed or reassigned sessions.
  const int split=value.indexOf('@'); // A secondary pack command always includes the address seen by the operator.
  if ((split<0 && !p->isHouse) || (split>=0 && strcasecmp(value.substring(split+1).c_str(),p->jbdMac))) { message="Battery changed. Reopen its controls."; return false; } // Avoid applying a delayed command to a replacement.
  const String choice=split<0?value:value.substring(0,split); // Preserve existing house controls and their protocol.
  const bool enabled=choice=="true" || choice=="1"; // Match exactly the accepted switch inputs.
  if (!enabled && choice!="false" && choice!="0") { message="Choose On or Off."; return false; } // Reject ambiguous values before any write.
  if (operation=="pack_heat" && !p->isHouse) return p->requestJbdHeater(enabled,controllerConfig.batteryHeaterStartC,controllerConfig.batteryHeaterStopC,message); // Leave house mode unchanged and preserve all local heater limits.
  if (operation!="charge_fet" && operation!="discharge_fet") { message="Choose a battery switch."; return false; } // Allow only the named switch actions.
  const auto &b=p->batteryState; // Take the companion switch from the very same session.
  return p->requestJbdFets(operation=="charge_fet"?enabled:b.chargeFet,operation=="discharge_fet"?enabled:b.dischargeFet,message); // Require matching readback before success.
} // All wire writes remain owned by the selected session.
