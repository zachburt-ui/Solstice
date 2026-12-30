// Renogy PUH. The wired remote owns power. Bluetooth only reads the selected inverter.
// The register and Bluetooth references, including model differences, are in PERIPHERAL_REFERENCE.md.
#include <host/ble_gap.h> // Use the same NimBLE central as the battery and charger.
#include <host/ble_gatt.h> // Discover characteristics and subscribe without blocking the control task.
#include <host/ble_hs.h> // Distinguish discovery completion from a transport error.
#include <host/ble_hs_id.h> // Use the configured local radio identity.
#include <host/ble_uuid.h> // Match short service and characteristic identifiers.
#include <os/os_mbuf.h> // Notifications may span multiple controller buffers.
#include <freertos/queue.h> // Copy events from the radio task before returning.

// The PUH family uses unit 32 and read-holding-registers. No arbitrary register or write interface is exposed.
struct PuhProtocol { // This decoder has no radio, storage, relay or time dependencies.
  enum Group : uint8_t { Identity, Electrical, Load, Battery, Faults, Machine, Warnings, Count }; // Only known read blocks are allowed.
  struct Query { uint16_t first, count; }; // All addresses are decimal wire addresses.
  static constexpr Query queries[Count]={{4302,25},{4000,32},{4408,6},{4328,1},{4398,4},{4405,1},{4393,1}}; // Model, native telemetry and independent optional fields.
  static constexpr size_t frameSize=5+2*32; // Largest response includes station, function, length and checksum.
  static constexpr uint32_t staleMs=15000; // Stop publishing old measurements after missed cycles.
  static constexpr uint32_t pollMs=5000; // One sequence at a time, independent of dashboard traffic.
  static constexpr uint32_t gapMs=300; // The inverter needs a short gap between reads.
  enum Result : uint8_t { More, Complete, Exception, Damaged }; // A partial notification never updates the page.
  uint8_t bytes[frameSize]{}; // Reassemble one outstanding request only.
  size_t used=0; // Clear on a new request or session.
  static uint16_t checksum(const uint8_t *data,size_t length) { // Standard Modbus RTU CRC16 in low byte first order.
    uint16_t crc=0xffff; // Each request and reply starts a new checksum.
    while (length--) { // Include the address and function.
      crc^=*data++; // Mix each octet into the low byte.
      for (uint8_t bit=0;bit<8;++bit) crc=(crc>>1)^((crc&1U)?0xa001U:0U); // Shift one byte through the reflected polynomial.
    } // A complete valid message has a zero remainder.
    return crc; // Used for both directions of the read transaction.
  } // Never accept an unchecked reply.
  void request(Group group,uint8_t (&out)[8]) { // Prepare a single read-only transaction.
    used=0; const auto &q=queries[group]; // Discard fragments of the previous block.
    out[0]=0x20; out[1]=0x03; // Unit ID and read holding registers.
    out[2]=uint8_t(q.first>>8); out[3]=uint8_t(q.first); // Most significant register byte first.
    out[4]=uint8_t(q.count>>8); out[5]=uint8_t(q.count); // Word count, not byte count.
    const uint16_t crc=checksum(out,6); out[6]=uint8_t(crc); out[7]=uint8_t(crc>>8); // RTU checksum is little endian.
  } // The only application payload sent to the inverter is this read.
  Result append(Group group,const uint8_t *fragment,size_t length) { // A notification may contain a single byte or an entire reply.
    if (!length || length>sizeof(bytes)-used) return Damaged; // Never truncate or join two replies.
    memcpy(bytes+used,fragment,length); used+=length; // Preserve previous fragments until the last byte.
    if (bytes[0]!=0x20 || (used>1 && bytes[1]!=3 && bytes[1]!=0x83)) return Damaged; // Reject foreign units and operations.
    if (used<3) return More; // Need the length or exception code.
    const bool exception=bytes[1]==0x83; // Exceptions have a fixed five-byte shape.
    if (!exception && bytes[2]!=2*queries[group].count) return Damaged; // Reject a reply to another block.
    const size_t expected=exception?5U:5U+bytes[2]; // Include both checksum bytes.
    if (used<expected) return More; // More fragments are still expected.
    if (used!=expected || checksum(bytes,used)) return Damaged; // Do not refresh timestamps on corrupt frames.
    return exception?Exception:Complete; // The caller handles unsupported optional groups individually.
  } // Consume the response before scheduling the next request.
  uint16_t word(size_t index) const { // Read a validated big-endian register.
    return (uint16_t(bytes[3+2*index])<<8)|bytes[4+2*index]; // The header consumes three bytes.
  } // Only complete groups reach the decoder.
  const char *model() const { // Identify the model, never rely on a device name or a generic service.
    if (used!=55 || bytes[2]!=50) return nullptr; // Identity is a distinct 25-word response.
    char text[51]{}; size_t n=0; // Allow the vendor's fixed-width NUL padding.
    for (size_t i=3;i<53;++i) { // Skip the frame header and CRC.
      const uint8_t ch=bytes[i]; // Keep printable model text and its original order.
      if (ch>=33 && ch<=126) text[n++]=char(ch); // Names may be padded with blanks.
    } // Neither the serial nor a pairing secret is published.
    static constexpr const char *models[]={"RIV1210PU-126","RIV1220PU-126","RIV1230PU-126","R-INVT-PUH1-101235","R-INVT-PUH1-201235","R-INVT-PUH1-301235"}; // Read the actual PUH model, never guess from a nickname.
    for (const auto *sku:models) if (strstr(text,sku)) return sku; // Padding and version text follow the identifier.
    return nullptr; // A charger, battery or unrelated inverter must never be labelled PUH.
  } // Other sizes and inverter chargers do not inherit this register map.
  struct Data { // Values remain attached to one registry ID and one hardware address.
    uint32_t received[Count]{}; // A missing optional field cannot become a healthy zero.
    uint8_t available=0; // One bit per successfully decoded block.
    uint16_t main[32]{},load[6]{},fault[4]{},warnings=0,machine=0; // Retain raw words for diagnostics and later comparison.
    uint16_t currentRaw=0; // The wider Renogy family reports tenths of an amp here.
    bool observedDischarge=false; // Some PUH units always return zero for the charger block.
    void accept(Group group,const PuhProtocol &reply,uint32_t now) { // Commit a fully checked message as one block.
      switch (group) { // Never use a charging field as bank SOC or a source command.
        case Electrical: for (size_t i=0;i<32;++i) main[i]=reply.word(i); break; // AC input, AC output, battery and temperature.
        case Load: for (size_t i=0;i<6;++i) load[i]=reply.word(i); break; // Output watts and volt-amps are different quantities.
        case Battery: currentRaw=reply.word(0); break; // Read only the inverter battery-current word. Adjacent charger registers may not exist.
        case Faults: for (size_t i=0;i<4;++i) fault[i]=reply.word(i); break; // Keep all four concurrent faults.
        case Machine: machine=reply.word(0); break; // Operating mode is distinct from AC presence at DI1.
        case Warnings: warnings=reply.word(0); break; // Bit mask, independent of the fault list.
        default: break; // Model acceptance is performed by the connection owner.
      } // A complete but unsupported optional value stays unavailable.
      received[group]=now; available|=uint8_t(1U<<group); // Zero uptime and uptime rollover are valid.
      if (group==Battery && currentRaw>0x8000 && currentRaw<0xffff && fresh(Electrical,now) && main[2] && main[2]!=0xffff && main[3] && main[3]!=0xffff) observedDischarge=true; // A constant zero is no demonstration of current sensing.
    } // Only fresh data may be displayed as current.
    bool fresh(Group group,uint32_t now) const { return (available&(1U<<group)) && now-received[group]<=staleMs; } // Independently expire each reply.
    float batteryAmps(uint32_t now) const { // Retain Renogy's sign convention, negative is discharge.
      if (!fresh(Battery,now) || !fresh(Electrical,now) || !observedDischarge || currentRaw==0xffff || currentRaw==0x8000) return NAN; // Do not borrow the shunt or infer amps from watts.
      if (!currentRaw && main[3] && main[3]!=0xffff && main[0]==0) return NAN; // A running inverter with load cannot prove zero battery draw.
      return float(int16_t(currentRaw))*0.1f; // No charger limits or bank totals consume this value.
    } // Keep missing battery amps explicit.
    float loadAmps(uint32_t now) const { // Resolve conflicting 0.1 A family and 0.01 A PUH scales with the measured apparent power.
      if (!fresh(Load,now) || !fresh(Electrical,now) || load[0]==0xffff || load[2]==0xffff || !main[2] || main[2]==0xffff) return NAN; // Require voltage for the cross-check.
      const float volts=main[2]*0.1f, fine=load[0]*0.01f, coarse=load[0]*0.1f; // The PUH-specific implementation reports hundredths.
      const float tolerance=1.0f+volts*0.055f; // Allow a whole VA and half of the coarser current step, including rounding.
      const bool hundredths=fabsf(fine*volts-load[2])<=tolerance, tenths=fabsf(coarse*volts-load[2])<=tolerance; // Reject conflicting scales.
      if (!load[0] && !load[2] && !main[3]) return 0; // All independent load values agree at idle.
      return hundredths==tenths ? NAN : (hundredths?fine:coarse); // Omit an ambiguous number instead of guessing the scale.
    } // AC output current remains directly available from register 4003.
  }; // End of the per-device readings.
}; // The same protocol code is used by firmware and the host checks.


// A single radio connection rotates among configured PUHs. Each reading belongs to an ID and address.
struct PuhMonitor : PuhProtocol { // The service loop alone changes connection and sample state.
  struct Seen { // The scanner only supplies discovery hints.
    char address[18]{}; // Never use a Bluetooth nickname as a persistent key.
    uint32_t when=0; // Do not offer equipment that left the area.
    uint8_t type=0; // Public or random peer address from the advertisement.
    int rssi=0; // Discovery signal, not a claimed connected-link measurement.
    bool recent(uint32_t now) const { return address[0] && uint32_t(now-when)<30000; } // A disconnected peer must advertise again.
  }; // Discovery never changes wiring.
  struct Peer { // Keep a separate history for every configured inverter.
    char id[sizeof(ModularDeviceRecord::id)]{}, address[18]{}; // Bind this connection to the selected equipment.
    Seen seen{}; // Only this field is shared with the scanner, under scanLock.
    Data data{}; // Decode responses only after validating the remote identity.
    const char *sku=nullptr, *state="Searching"; // Plain, short phrases for the existing device page.
    uint32_t lastAttempt=0, waitMs=0, errors=0, good=0; // Back off retries independently of the shared scan.
    uint8_t unsupported=0; uint32_t retryOptional=0; // A missing optional word never invalidates the main readings.
    bool identified=false; // Reset on disconnect or replacement.
    bool matches(const ModularDeviceRecord &r) const { // Reject previously saved samples from a replaced unit.
      const char *a=puhAddress(r); // Fetch only the selected profile's address.
      return a && r.enabled && r.used && !strcmp(id,r.id) && !strcasecmp(address,a); // Never pair by array position.
    } // Only the configured peer can supply a reading.
  }; // Peer records hold no relay commands.
  portMUX_TYPE scanLock=portMUX_INITIALIZER_UNLOCKED; // Protect only short, bounded scanner copies.
  Seen candidates[12]{}; // Recent nearby devices are separate from the unlimited saved equipment list.
  std::vector<Peer> peers; // A Generic installation allocates no Bluetooth client.
  std::atomic<bool> listening{false}; // Skip address parsing for unrelated traffic on Generic installations.
  uint32_t epoch=0; bool initialized=false; // Follow edits through the shared registry revision.
  size_t active=SIZE_MAX, cursor=0; // At most one live radio link across the inverter group.
  Peer *lookup(const ModularDeviceRecord &r) { // Look up telemetry with both parts of its identity.
    for (auto &p:peers) if (p.matches(r)) return &p; // Match only a complete configured endpoint.
    return nullptr; // Setup edits can precede the next service pass.
  } // Never expose stale data during this interval.
  void observe(BLEAdvertisedDevice &device) { // Called on the existing scanner thread.
    bool candidate=false; // Report only Renogy inverter candidates in the picker.
    if (device.haveName()) { // Some packets carry the name only in a scan response.
      const String name=device.getName(); // Do not expose arbitrary nearby names to the dashboard.
      candidate=name.startsWith("RNGRIU") || name.startsWith("BT-TH") || name.startsWith("RIV1210PU") || name.startsWith("RIV1220PU") || name.startsWith("RIV1230PU") || name.startsWith("R-INVT-PUH"); // Identity is checked later.
    } // A manually entered address also works without a local name.
    if (!candidate && !listening.load()) return; // Avoid work for unrelated sensors.
    Seen item{}; item.when=millis(); item.type=uint8_t(device.getAddressType()); item.rssi=device.getRSSI(); // Record the actual address type.
    const String mac=device.getAddress().toString(); strlcpy(item.address,mac.c_str(),sizeof(item.address)); // Preserve the scanner's address order.
    portENTER_CRITICAL(&scanLock); // Copy the observation before the registry can be swapped.
    for (auto &p:peers) if (!strcasecmp(p.address,item.address)) p.seen=item; // A configured inverter may suppress its name.
    if (candidate) { // Replace the oldest nearby candidate, never a saved device.
      Seen *slot=candidates; // Always have a replacement in a busy area.
      for (auto &s:candidates) { // Reuse an existing entry for multiple advertisements.
        if (!strcasecmp(s.address,item.address)) { slot=&s; break; } // A scan response updates the same device.
        if (!s.address[0] || (slot->address[0] && item.when-s.when>item.when-slot->when)) slot=&s; // Prefer empty slots.
      } // Keep the critical section independent of heap allocations.
      *slot=item; // Publish the complete observation at once.
    } // Name matches are candidates, never accepted connections.
    portEXIT_CRITICAL(&scanLock); // Leave response processing on the main task.
  } // No scanner or power commands are issued here.
  Seen snapshot(const Seen &item) { // A callback can update the same advertisement at any time.
    portENTER_CRITICAL(&scanLock); Seen copy=item; portEXIT_CRITICAL(&scanLock); // Copy before formatting or connecting.
    return copy; // Consumers operate without holding the scanner lock.
  } // No allocation on the radio callback.
  String nearby() { // Offer candidate addresses only in the inverter editor.
    String s="["; const uint32_t now=millis(); // A fresh scan result is optional for manual setup.
    for (const auto &slot:candidates) { // Do not expose nearby non-inverter devices.
      const Seen v=snapshot(slot); if (!v.recent(now)) continue; // Expire old discoveries.
      if (s.length()>1) s+=','; // Separate complete entries.
      s+=String("{\"address\":\"")+v.address+"\",\"rssi\":"+v.rssi+"}"; // Only the formatted Bluetooth address and last signal.
    } // Leave recognition to the model query after saving.
    return s+"]"; // Empty arrays allow manual entry.
  } // This request never initiates a connection.
  enum Phase : uint8_t { Idle, Waiting, Connecting, Services, NotifyChars, WriteChars, Descriptor, Subscribe, Wake, Delay, Read, Closing }; // One outstanding procedure on this connection.
  enum Kind : uint8_t { Open, Closed, Service, Characteristic, Cccd, Finished, Ack, Packet }; // Small complete messages for the service task.
  struct Event { // No pointer into a NimBLE buffer survives its callback.
    Kind kind{}; uint32_t token=0; int error=0; // Ignore callbacks from a retired connection.
    uint16_t conn=0, uuid=0, start=0, end=0; // Reuse handle fields for service and characteristic discovery.
    uint8_t length=0, payload[frameSize]{}; // Support both fragmented and whole notifications.
  }; // The first connection allocates the bounded queue, not the Generic profile.
  static inline QueueHandle_t events=nullptr; // One receiver for the one shared monitoring session.
  static inline std::atomic<uint32_t> dropped{0}; // Never convert a missing packet into a good sample.
  static int post(Event &e,void *ctx) { // NimBLE callbacks cannot wait for the main loop.
    e.token=uint32_t(reinterpret_cast<uintptr_t>(ctx)); // Tokens have no address lifetime.
    if (xQueueSend(events,&e,0)!=pdTRUE) { // Force a clean resubscription on loss.
      dropped.store(e.token); // Recovery belongs to the matching connection.
      if (e.kind==Open && !e.error) ble_gap_terminate(e.conn,BLE_ERR_REM_USER_CONN_TERM); // Do not leak an unattached link.
    } // Other callbacks never change controller state.
    return 0; // Continue the host event loop.
  } // No work is queued before events exists.
  static int gap(ble_gap_event *v,void *ctx) { // Capture only our own connection events.
    Event e{}; // Supply a new value for every message.
    if (v->type==BLE_GAP_EVENT_CONNECT) { e.kind=Open; e.conn=v->connect.conn_handle; e.error=v->connect.status; } // The connection handle is valid on success.
    else if (v->type==BLE_GAP_EVENT_DISCONNECT) { e.kind=Closed; e.conn=v->disconnect.conn.conn_handle; e.error=v->disconnect.reason; } // Mark the sample stale immediately.
    else if (v->type==BLE_GAP_EVENT_NOTIFY_RX) { // A reply can arrive before its request acknowledgement.
      e.kind=Packet; e.conn=v->notify_rx.conn_handle; e.start=v->notify_rx.attr_handle; // Check the source handle in the main loop.
      auto *om=v->notify_rx.om; const size_t len=om?OS_MBUF_PKTLEN(om):0; // Never truncate a long frame.
      if (!len || len>sizeof(e.payload) || os_mbuf_copydata(om,0,int(len),e.payload)) e.error=-1; // Reject overlength or incomplete packets.
      else e.length=uint8_t(len); // Ignore any uninitialized tail space.
    } else return 0; // Ignore radio events owned by the host stack.
    return post(e,ctx); // The controller never waits for a BLE packet.
  } // GAP owns the connection lifetime.
  static int discoveryDone(uint16_t conn,const ble_gatt_error *err,void *ctx) { // Normalize completion across discovery callbacks.
    Event e{}; e.kind=Finished; e.conn=conn; e.error=err->status==BLE_HS_EDONE?0:err->status; // An interrupted search is not success.
    return post(e,ctx); // Continue discovery in order.
  } // Drop unrelated services before they fill the queue.
  static int serviceFound(uint16_t conn,const ble_gatt_error *err,const ble_gatt_svc *svc,void *ctx) { // Locate both Renogy services.
    if (err->status || !svc) return discoveryDone(conn,err,ctx); // Handle the terminal callback separately.
    Event e{}; e.uuid=ble_uuid_u16(&svc->uuid.u); if (e.uuid!=0xffd0 && e.uuid!=0xfff0) return 0; // Only the expected UART endpoints.
    e.kind=Service; e.conn=conn; e.start=svc->start_handle; e.end=svc->end_handle; return post(e,ctx); // Preserve both bounds.
  } // Discover only within these service ranges.
  static int charFound(uint16_t conn,const ble_gatt_error *err,const ble_gatt_chr *ch,void *ctx) { // Bound the notification descriptor search to its own characteristic.
    if (err->status || !ch) return discoveryDone(conn,err,ctx); // All service characteristics have been reported.
    Event e{}; e.kind=Characteristic; e.conn=conn; e.uuid=ble_uuid_u16(&ch->uuid.u); // Unrelated UUIDs still bound descriptor searches.
    e.start=ch->def_handle; e.end=ch->val_handle; e.length=ch->properties; return post(e,ctx); // Keep the properties with the handle.
  } // Never write a request to a handle discovered on another link.
  static int descriptorFound(uint16_t conn,const ble_gatt_error *err,uint16_t,const ble_gatt_dsc *dsc,void *ctx) { // Find the notification subscription descriptor.
    if (err->status || !dsc) return discoveryDone(conn,err,ctx); // Advance only on completion.
    if (ble_uuid_u16(&dsc->uuid.u)!=0x2902) return 0; // Ignore labels and vendor descriptors.
    Event e{}; e.kind=Cccd; e.conn=conn; e.start=dsc->handle; return post(e,ctx); // Subscribe only on the matching CCCD.
  } // One subscription per connection.
  static int acknowledged(uint16_t conn,const ble_gatt_error *err,ble_gatt_attr *,void *ctx) { // Report subscription, optional wake and request completion.
    Event e{}; e.kind=Ack; e.conn=conn; e.error=err->status; return post(e,ctx); // An ATT acknowledgement is never a meter reading.
  } // Only checked Modbus responses supply measurements.
  Phase phase=Idle; uint32_t token=0, since=0, started=0, interval=0; // Unsigned elapsed times also work across millis rollover.
  struct Handles { // All handles expire at disconnection.
    uint16_t notifyFirst=0,notifyLast=0,writeFirst=0,writeLast=0; // Service boundaries.
    uint16_t notify=0,notifyEnd=0,write=0,wake=0,cccd=0; // Discovered attributes, never fixed handle numbers.
  } handles; // An optional FFD4 read prepares each measurement cycle.
  ble_addr_t peer{}; uint16_t conn=BLE_HS_CONN_HANDLE_NONE; // Only this connection can be released by this driver.
  Group group=Identity; bool ack=false; Result result=More; // Both acknowledgement and a valid reply are needed.
  void *context() const { return reinterpret_cast<void *>(uintptr_t(token)); } // Link every callback to its originating session.
  void stage(Phase next,uint32_t now) { phase=next; since=now; } // Bound each operation separately.
  bool owns(uint16_t handle) const { // Reject recycled handles before closing an old session.
    ble_gap_conn_desc desc{}; // The peer's over-the-air identity came from the shared scan.
    return handle!=BLE_HS_CONN_HANDLE_NONE && !ble_gap_conn_find(handle,&desc) && !memcmp(desc.peer_ota_addr.val,peer.val,6); // Never close an unrelated central link.
  } // A dropped connection is already released.
  void finish(uint32_t now) { // Release the shared slot without commanding any output.
    conn=BLE_HS_CONN_HANDLE_NONE; active=SIZE_MAX; stage(Idle,now); // Retire a connection after its own disconnect event.
  } // The next enabled peer may proceed.
  void closeLink(uint32_t now,const char *why,uint32_t retry=5000) { // Failure leaves all wired controls available.
    if (active<peers.size()) { // A removed profile no longer has a destination.
      auto &p=peers[active]; p.state=why; p.lastAttempt=now; p.waitMs=retry; // Do not hammer an unavailable adapter.
      if (retry) { ++p.errors; p.identified=false; p.data.available=0; p.data.observedDischarge=false; } // Drop stale readings on a communications fault.
    } // On ordinary rotation retain the last good sample until expiry.
    if (owns(conn)) { stage(Closing,now); ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM); } // Release only the inverter link.
    else finish(now); // The host has already released it.
  } // No blocking disconnect loop.
  void begin(Phase next,int status,uint32_t now) { // Never wait on a command the host refused.
    if (status) closeLink(now,"Reconnecting"); // Back off and retry from fresh discovery.
    else stage(next,now); // An accepted operation must still complete via its callback.
  } // Keep electrical control independent of radio timing.
  void sync(uint32_t now) { // Reconcile only after a real registry change.
    const uint32_t revision=morningstarRegistryEpoch(); if (initialized && revision==epoch) return; // No repeated allocations during steady operation.
    std::vector<Peer> next; size_t keep=SIZE_MAX; // Build outside the scanner's critical section.
    for (const auto &r:modularDevices) { // Do not create a client for a disabled or Generic device.
      const char *mac=puhAddress(r); if (!mac || !r.used || !r.enabled) continue; // An absent record releases radio ownership.
      next.emplace_back(); auto &p=next.back(); // One saved identity per configured peer.
      strlcpy(p.id,r.id,sizeof(p.id)); strlcpy(p.address,mac,sizeof(p.address)); // Preserve ID and address separately.
      if (auto *old=lookup(r)) { // Keep an unchanged link through unrelated edits.
        if (active<peers.size() && old==&peers[active]) keep=next.size()-1; // Reordering cannot redirect a reply.
        portENTER_CRITICAL(&scanLock); p=*old; portEXIT_CRITICAL(&scanLock); // Copy the advertisement and complete reading consistently.
      } // A replacement starts with no measurements.
    } // Only memory changes above.
    if (active<peers.size() && keep==SIZE_MAX) { // Cancel only this session when its owner disappears.
      if (phase==Connecting && ble_gap_conn_active()) ble_gap_conn_cancel(); // No second initiator is allowed while this one is opening.
      if (owns(conn)) ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM); // A disabled inverter must release its link.
      finish(now); // Late successful opens are released in dispatch.
    } // Do not close on a change to another record.
    portENTER_CRITICAL(&scanLock); peers.swap(next); portEXIT_CRITICAL(&scanLock); // The scanner never retains a vector pointer.
    active=keep; cursor=0; listening.store(!peers.empty()); epoch=revision; initialized=true; // Generic needs no radio resources.
  } // Memory for removed peers is released after unlocking.
  size_t ready(uint32_t now) { // Fairly select peers that are present and past any retry interval.
    for (size_t i=0;i<peers.size();++i) { // Skip unpowered devices immediately.
      const size_t index=(cursor+i)%peers.size(); const auto &p=peers[index]; // Rotate only when another peer is ready.
      if (index!=active && now-p.lastAttempt>=p.waitMs && snapshot(p.seen).recent(now)) return index; // A saved address alone is never an air-time reservation.
    } // Leave all other links undisturbed.
    return SIZE_MAX; // No candidate needs a slot.
  } // Reuse this condition in the battery scheduler.
  void connect(uint32_t now) { // The shared scanner has yielded to this session.
    const Seen seen=snapshot(peers[active].seen); // Use the address type actually observed.
    if (!seen.recent(now)) { finish(now); return; } // A vanished peer must not stall the scanner.
    peer.type=seen.type; // NimBLE stores the last printed byte first.
    for (size_t i=0;i<6;++i) peer.val[5-i]=uint8_t(strtoul(seen.address+3*i,nullptr,16)); // The scanner provided the canonical hex MAC.
    uint8_t own=0; int status=ble_hs_id_infer_auto(0,&own); // Use the existing radio address.
    handles=Handles{}; if (!++token) ++token; // Never accept callbacks from a previous session.
    if (!status) status=ble_gap_connect(own,&peer,3500,nullptr,gap,context()); // Asynchronous and bounded.
    begin(Connecting,status,now); // Connection success only starts service discovery.
  } // No interaction with the remote output.
  bool newCycle=false; // The first electrical read follows identification in the same wake cycle.
  void schedule(Group next,uint32_t now,uint32_t pause,bool restart=false) { // Only a completed pass schedules another adapter wake.
    newCycle=restart; group=next; interval=pause; stage(Delay,now); // The main loop keeps running while waiting.
  } // No device can slow down the transfer or heater control paths.
  void requestBlock(uint32_t now) { // Issue only a fixed, documented read.
    uint8_t bytesOut[8]; request(group,bytesOut); ack=false; result=More; // Reset all fragments and acknowledgements.
    begin(Read,ble_gattc_write_flat(conn,handles.write,bytesOut,sizeof(bytesOut),acknowledged,context()),now); // The adapter requires write-with-response for reads.
  } // No Modbus write function is exposed.
  void startCycle(uint32_t now) { // Some Renogy adapters need a read of their wake characteristic.
    auto &p=peers[active]; if (p.unsupported && now-p.retryOptional>=300000U) p.unsupported=0; // Recheck silent fields without delaying every poll.
    started=now; // Keep the main poll interval independent of optional readings.
    if (handles.wake) begin(Wake,ble_gattc_read(conn,handles.wake,acknowledged,context()),now); // Wake only an advertised readable characteristic.
    else requestBlock(now); // The basic interface has no wake step.
  } // Initial identification precedes measurements on every connection.
  void acceptReply(uint32_t now) { // Join the notification with its transport acknowledgement.
    if (!ack || result==More) return; // Either can arrive first on the controller.
    auto &p=peers[active]; const uint8_t mask=uint8_t(1U<<group); // Mark unsupported fields independently.
    if (result==Damaged) { closeLink(now,"Invalid reply"); return; } // Reestablish framing before another poll.
    if (result==Exception) { // Unsupported charger registers are common on pure inverters.
      if (group<=Electrical) { closeLink(now,"Read refused",30000); return; } // A supported identity and main block are essential.
      if (bytes[2]==1 || bytes[2]==2 || bytes[2]==3) { p.unsupported|=mask; p.retryOptional=now; } // Avoid repeated queries for unsupported words.
      p.data.available&=uint8_t(~mask); // Never reuse an old value after an exception.
    } else if (group==Identity) { // Name and services alone are insufficient for protocol selection.
      p.sku=model(); if (!p.sku) { closeLink(now,"Check inverter model",60000); return; } // An unknown unit is never polled as PUH.
      p.identified=true; p.state="Reading"; // The primary electrical block still has to arrive.
    } else { // A valid response has the right function, size and checksum.
      p.data.accept(group,*this,now); // Timestamp each independent measurement group.
      if (group==Electrical) { ++p.good; p.state="Connected"; } // An active link alone never supplies healthy telemetry.
    } // Finish the shortest useful measurement set first.
    uint8_t next=uint8_t(group)+1; // Skip only groups that this particular peer refused.
    while (next<Count && (p.unsupported&(1U<<next))) ++next; // Preserve support on the next profile.
    if (next<Count) { schedule(Group(next),now,gapMs); return; } // Let the adapter finish the previous transaction.
    if (ready(now)!=SIZE_MAX) { closeLink(now,"Last reading",0); return; } // Other configured inverters share this radio slot.
    const uint32_t elapsed=now-started; // A slow cycle must not produce back-to-back reads.
    schedule(Electrical,now,elapsed+gapMs<pollMs?pollMs-elapsed:gapMs,true); // Refresh while remaining connected.
  } // The real clock determines freshness.
  void discovery(uint32_t now) { // Discover both service groups before requesting any data.
    auto &h=handles; // Handles are connection-local, never assumed from another device.
    if (phase==Services && h.notifyFirst && h.writeFirst) { // Require both directions.
      h.notifyEnd=h.notifyLast; // A later characteristic may shorten the descriptor range.
      begin(NotifyChars,ble_gattc_disc_all_chrs(conn,h.notifyFirst,h.notifyLast,charFound,context()),now); // Locate the receiving endpoint first.
    } else if (phase==NotifyChars && h.notify && h.notifyEnd>h.notify) { // A descriptor must fit after the value.
      begin(WriteChars,ble_gattc_disc_all_chrs(conn,h.writeFirst,h.writeLast,charFound,context()),now); // Find the request and optional wake endpoints.
    } else if (phase==WriteChars && h.write) { // Require an acknowledged transport.
      begin(Descriptor,ble_gattc_disc_all_dscs(conn,h.notify,h.notifyEnd,descriptorFound,context()),now); // Do not touch another characteristic's subscription.
    } else if (phase==Descriptor && h.cccd) { // Subscribe once per new connection.
      const uint8_t enabled[]={1,0}; // Notify, little endian.
      begin(Subscribe,ble_gattc_write_flat(conn,h.cccd,enabled,sizeof(enabled),acknowledged,context()),now); // Wait for acknowledgement before reading.
    } else closeLink(now,"Check Bluetooth model",30000); // The endpoint is not the expected Renogy service.
  } // Relearn all handles after a disconnect.
  void dispatch(const Event &e,uint32_t now) { // Process one callback on the controller thread.
    if (e.token!=token || active>=peers.size() || (e.kind==Open && phase!=Connecting)) { // Ignore retired callbacks after edit or removal.
      if (e.kind==Open && !e.error && e.conn!=conn && owns(e.conn)) ble_gap_terminate(e.conn,BLE_ERR_REM_USER_CONN_TERM); // Release a cancelled open that raced removal.
      return; // Nothing else from the old peer can modify the new readings.
    } // Only the current session may advance.
    auto &p=peers[active]; auto &h=handles; // Current owner and handles.
    if (e.kind==Open) { // The connection belongs to this session.
      if (e.error) { closeLink(now,"Reconnecting"); return; } // A failed open has no valid handle.
      conn=e.conn; p.state="Identifying"; p.identified=false; // The device name has not established the model.
      begin(Services,ble_gattc_disc_all_svcs(conn,serviceFound,context()),now); return; // Find the endpoints each time.
    } // Other callbacks must also carry the correct handle.
    if (e.conn!=conn) return; // Ignore data from another session.
    if (e.kind==Closed) { // An unexpected disconnect immediately invalidates current readings.
      if (phase!=Closing) { conn=BLE_HS_CONN_HANDLE_NONE; closeLink(now,"Reconnecting"); } // Retry only after a new advertisement.
      else finish(now); // Normal rotation and cleanup need no second close.
      return; // Never handle more data on a disconnected link.
    } // Preserve the reason until a retry begins.
    if (phase==Closing) return; // Suppress tail replies while terminating.
    if (e.error) { closeLink(now,"Bluetooth error"); return; } // No read is accepted after a transport failure.
    if (e.kind==Service && phase==Services) { // Restrict discovery to the two Renogy services.
      if (e.uuid==0xfff0) { h.notifyFirst=e.start; h.notifyLast=e.end; } // Notifications.
      if (e.uuid==0xffd0) { h.writeFirst=e.start; h.writeLast=e.end; } // Requests.
    } else if (e.kind==Characteristic && phase==NotifyChars) { // Bound the subscription before the next characteristic.
      if (h.notify && e.start>h.notify && e.start<=h.notifyEnd) h.notifyEnd=e.start-1; // NimBLE enumerates in handle order.
      if (e.uuid==0xfff1 && (e.length&BLE_GATT_CHR_PROP_NOTIFY)) h.notify=e.end; // Require notifications.
    } else if (e.kind==Characteristic && phase==WriteChars) { // Separate the wake read from the request endpoint.
      if (e.uuid==0xffd1 && (e.length&BLE_GATT_CHR_PROP_WRITE)) h.write=e.end; // No fire-and-forget requests.
      if (e.uuid==0xffd4 && (e.length&BLE_GATT_CHR_PROP_READ)) h.wake=e.end; // The wake characteristic is optional.
    } else if (e.kind==Cccd && phase==Descriptor) h.cccd=e.start; // This descriptor belongs to FFF1.
    else if (e.kind==Finished) discovery(now); // Start one next operation after a complete discovery phase.
    else if (e.kind==Ack && phase==Subscribe) { group=Identity; startCycle(now); } // No unverified model readings.
    else if (e.kind==Ack && phase==Wake) requestBlock(now); // The wake value itself is not telemetry.
    else if (e.kind==Ack && phase==Read) { ack=true; acceptReply(now); } // A notification may already be complete.
    else if (e.kind==Packet && e.start==h.notify && phase==Read) { // No unsolicited state changes.
      result=append(group,e.payload,e.length); acceptReply(now); // Validate only the requested group.
    } // Any unrelated indication is ignored.
  } // Callbacks cannot directly influence transfer selection.
  void tick() { // Called once per normal controller pass.
    const uint32_t now=millis(); sync(now); // Follow saved equipment and discard removed peers first.
    if (events) { // Release any last callbacks after removal.
      Event e{}; for (int i=0;i<12 && xQueueReceive(events,&e,0)==pdTRUE;++i) dispatch(e,now); // Bound work per control pass.
      if (dropped.exchange(0)==token && token && active<peers.size()) { closeLink(now,"Reply interrupted"); return; } // Do not accept a damaged stream.
    } // Use the existing shared central and discovery loop.
    if (peers.empty()) return; // Generic uses no client or queue.
    if (phase==Idle) { // Only pause discovery if an available peer can use the radio.
      if (jbdConnectionPending() || smartSolar30ControlConnecting() || !ble_hs_synced() || ble_gap_conn_active()) return; // Protection clients start first.
      const size_t next=ready(now); if (next==SIZE_MAX) return; // No inverter recently seen.
      if (!events) events=xQueueCreate(12,sizeof(Event)); // Allocate only on the first selected, visible inverter.
      if (!events) { peers[next].state="Waiting for memory"; peers[next].lastAttempt=now; peers[next].waitMs=10000; return; } // Do not block the radio on resource pressure.
      active=next; cursor=next+1; peers[next].state="Connecting"; stage(Waiting,now); // The shared scanner will yield.
    } // Give pending battery connections priority until the actual open.
    const uint32_t elapsed=now-since; // All waits are serviced without delay calls.
    if (phase==Waiting) { // Wait only until the scanner is idle.
      if (elapsed>2500) { closeLink(now,"Waiting for radio"); return; } // A busy host cannot indefinitely stop scanning.
      if (!bleScannerActive() && !jbdConnectionPending() && !smartSolar30ControlConnecting() && !ble_gap_conn_active()) connect(now); // Serialize radio opens.
    } else if (phase==Delay) { // Sleep between reads without stalling any other controller.
      if (elapsed>=interval) { if (newCycle) startCycle(now); else requestBlock(now); } // Wake only at a cycle boundary.
    } else if (phase==Closing) { // Recover a missing disconnect event.
      if (elapsed>=1500) { if (owns(conn)) { ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM); since=now; } else finish(now); } // Do not forget a live connection.
    } else if (phase==Connecting) { // NimBLE has its own shorter deadline.
      if (elapsed>4500) { if (ble_gap_conn_active()) ble_gap_conn_cancel(); closeLink(now,"Connection timed out"); } // Allow scanning to resume.
    } else if (elapsed>(phase==Read?2000U:4500U)) { // Require a new link after a missed reply so late words cannot be misidentified.
      if (phase==Read && group>Electrical && ack && !used) { peers[active].unsupported|=uint8_t(1U<<group); peers[active].retryOptional=now; } // Skip a silent optional block on reconnect.
      closeLink(now,"Reply timed out"); // A reading is never inferred from silence.
    } // Successful cycles leave the radio available for scans.
  } // End of nonblocking service.
  static bool fresh(const Peer &p,uint32_t now) { // Respect link failures and the age of the last actual reading.
    return p.identified && p.data.fresh(Electrical,now); // A service match cannot substitute for data.
  } // Both health and History use this rule.
  static float scaled(uint16_t raw,float factor,bool signedWord=false) { // Turn undefined Renogy words into missing values.
    if (raw==0xffff || (signedWord && raw==0x8000)) return NAN; // Avoid impossible readings from absent sensors.
    return (signedWord?float(int16_t(raw)):float(raw))*factor; // Preserve signed temperatures.
  } // No unit conversion is delegated to the UI.
  template<class Emit> static void readings(const Peer &p,uint32_t now,Emit emit) { // Keep API values and stored trends in the same units.
    const auto &d=p.data; const bool live=fresh(p,now), loadLive=live && d.fresh(Load,now); // Gate optional data separately.
    emit("battery_v",live?scaled(d.main[5],0.1f):NAN,"V"); // Voltage at the inverter DC input.
    emit("battery_a",live?d.batteryAmps(now):NAN,"A"); // Negative means discharge on the device register.
    emit("temperature_c",live?scaled(d.main[6],0.1f,true):NAN,"C"); // Inverter internal sensor, separate from cell temperatures.
    emit("ac_in_v",live?scaled(d.main[0],0.1f):NAN,"V"); // The inverter's own AC input.
    emit("ac_in_a",live?scaled(d.main[1],0.01f):NAN,"A"); // Never substitute for the camper AC power monitor.
    emit("ac_in_hz",live?scaled(d.main[9],0.01f):NAN,"Hz"); // Input frequency.
    emit("ac_out_v",live?scaled(d.main[2],0.1f):NAN,"V"); // Output voltage does not establish contact position.
    emit("ac_out_a",live?scaled(d.main[3],0.01f):NAN,"A"); // Output current is distinct from battery current.
    emit("ac_out_hz",live?scaled(d.main[4],0.01f):NAN,"Hz"); // Output frequency.
    emit("load_w",loadLive?scaled(d.load[1],1):NAN,"W"); // Real power at the AC load.
    emit("load_va",loadLive?scaled(d.load[2],1):NAN,"VA"); // Apparent power, never added to real power.
    emit("load_a",loadLive?d.loadAmps(now):NAN,"A"); // Cross-checked with apparent power.
  } // No guessed current or energy feeds the battery policy.
  String json(bool diagnostics) { // Project only saved and enabled endpoints.
    String out="["; const uint32_t now=millis(); // Avoid allocations for an empty installation.
    for (const auto &p:peers) { // Handles and addresses stay private to this connection.
      const auto *record=findModularDevice(p.id); if (!record || !p.matches(*record)) continue; // Respect immediate removal or replacement.
      const auto &d=p.data; const bool live=fresh(p,now); // Do not display cached values after expiry.
      if (out.length()>1) out+=','; // Separate inverter records.
      out+=String("{\"id\":\"")+modularJsonEscape(p.id)+"\",\"address\":\""+p.address+"\",\"model\":\""+(p.sku?p.sku:"")+"\",\"status\":\""+(!live && !strcmp(p.state,"Connected")?"Waiting for readings":p.state)+"\""; // Use verified identifiers and short states.
      out+=live?",\"fresh\":true":",\"fresh\":false"; // Wired output state remains a separate field in the local model.
      out+=",\"age_s\":"; out+=p.good?String((now-d.received[Electrical])/1000U):String("null"); // Never imply a reading before first contact.
      readings(p,now,[&](const char *metric,float value,const char *) { // Share the exact conversions with History.
        out+=String(",\"")+metric+"\":"+floatJson(value,2); // Missing values serialize as JSON null.
      }); // Keep a full stable key set while reconnecting.
      out+=",\"mode\":"; out+=live && d.fresh(Machine,now) && d.machine<=12?String(d.machine):String("null"); // Exclude unsupported states.
      out+=",\"warnings\":"; out+=live && d.fresh(Warnings,now) && d.warnings!=0xffff?String(d.warnings):String("null"); // Unknown cannot mean clear.
      out+=",\"faults\":"; bool got=false; // Missing words and zero fault codes have different meanings.
      if (live && d.fresh(Faults,now)) for (auto code:d.fault) if (code!=0xffff) got=true; // One supported register is sufficient to report a code.
      if (got) { // Return only populated fault slots.
        out+='['; bool comma=false; // Zero is an explicitly empty slot.
        for (auto code:d.fault) if (code && code!=0xffff) { if (comma) out+=','; out+=code; comma=true; } // Preserve all active codes.
        out+=']'; // An empty list means all supported slots were clear.
      } else out+="null"; // No confirmed fault read.
      if (diagnostics) { // The full snapshot carries the evidence needed to verify a particular inverter.
        const Seen last=snapshot(p.seen); // Avoid retaining a reference across a scan update.
        out+=",\"last_scan_dbm\":"; out+=last.address[0]?String(last.rssi):String("null"); // This is a discovery measurement only.
        out+=String(",\"reads\":")+p.good+",\"errors\":"+p.errors+",\"unsupported\":"+p.unsupported; // Counters belong to the current ID and address.
        out+=",\"register_4328\":"; out+=d.fresh(Battery,now)?String(d.currentRaw):String("null"); // Show the unsigned reply separately for support.
        out+=",\"register_4408\":"; out+=d.fresh(Load,now)?String(d.load[0]):String("null"); // Retain the original word beside the cross-checked load current.
        out+=d.observedDischarge?",\"discharge_seen\":true":",\"discharge_seen\":false"; // Do not equate a constant zero with a valid DC sensor.
      } // Keep diagnostic detail off the overview.
      out+='}'; // One complete device record.
    } // Preserve the saved order.
    return out+"]"; // An empty list never creates an inverter.
  } // The API cannot send commands via this reader.
}; // End of the Renogy transport.
static PuhMonitor puhMonitor; // One shared receiver for all registered PUH inverters.
void observeRenogyAdvertisement(BLEAdvertisedDevice &device) { puhMonitor.observe(device); } // Existing scanner callback.
bool renogyOpening() { return puhMonitor.phase==PuhMonitor::Connecting; } // Reserve the central initiator only while opening.
bool renogyConnectionPending() { return puhMonitor.phase==PuhMonitor::Waiting || renogyOpening(); } // Pause scanning only for connection setup.
bool renogyNeedsLink() { return puhMonitor.phase!=PuhMonitor::Idle || puhMonitor.ready(millis())!=SIZE_MAX; } // No slot is reserved for Generic.
void serviceRenogyInverters() { puhMonitor.tick(); } // Nonblocking service on the main control task.
bool renogyReadingFresh(const ModularDeviceRecord &record) { const auto *p=puhMonitor.lookup(record); return p && PuhMonitor::fresh(*p,millis()); } // Report actual inverter telemetry.
String renogyInverterJson(bool diagnostics) { return puhMonitor.json(diagnostics); } // Merge with the existing snapshot.
String nearbyInvertersJson() { return puhMonitor.nearby(); } // Read the existing discovery cache.
void appendRenogyMetrics(Print &out,const String &prefix,const ModularDeviceRecord &record) { // The log scheduler supplies a common timestamp.
  const auto *p=puhMonitor.lookup(record); const uint32_t now=millis(); // Bind each row to the configured device.
  if (!p || !PuhMonitor::fresh(*p,now)) return; // Never log zeros from an absent inverter.
  PuhMonitor::readings(*p,now,[&](const char *key,float value,const char *unit) { // Share field names and units with the device page.
    appendScalar(out,prefix,record.id,key,value,unit,isfinite(value),true,"measured"); // Only fresh finite values become rows.
  }); // No energy accounting or relay change is triggered.
} // End of the inverter logging hook.
