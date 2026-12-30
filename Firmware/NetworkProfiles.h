#pragma once
// Ethernet validation, link probes, hotspot and routing profiles.
static uint32_t ethernetAddressBits(const IPAddress &address) {
  return (uint32_t(address[0]) << 24) | (uint32_t(address[1]) << 16) |
         (uint32_t(address[2]) << 8) | uint32_t(address[3]);
}

bool ethernetConfigurationChangePending() { return ethernetApplyMs || ethernetTrialStartedMs; }
bool hotspotConfigurationChangePending() { return hotspotApplyMs || hotspotRestartAtMs || hotspotBootTrial || hotspotSurveyDeadline || WifiProfileJournal::trial; } // Serialize card-backed radio trials with settings and OTA.

static bool parseEthernetAddress(const String &text, IPAddress &address) {
  if (!text.length() || text.length() > 15) return false;
  for (size_t i = 0; i < text.length(); ++i) {
    const char c = text[i];
    if (c != '.' && (c < '0' || c > '9')) return false;
  }
  return address.fromString(text) && address.toString() == text;
}

static bool usableEthernetAddress(const IPAddress &address) {
  return address[0] && address[0] != 127 && address[0] < 224;
}

static bool parseEthernetProfile(const String &encoded, EthernetProfile &profile) {
  profile = {};
  if (encoded == "dhcp") return true;
  if (!encoded.startsWith("manual,") || encoded.length() > 70) return false;
  IPAddress *addresses[] = {&profile.ip, &profile.subnet, &profile.gateway, &profile.dns};
  int start = 7;
  for (size_t i = 0; i < 4; ++i) {
    const int end = i == 3 ? encoded.length() : encoded.indexOf(',', start);
    if (end < 0 || !parseEthernetAddress(encoded.substring(start, end), *addresses[i])) return false;
    start = end + 1;
  }
  const uint32_t ip = ethernetAddressBits(profile.ip), mask = ethernetAddressBits(profile.subnet);
  const uint32_t hostMask = ~mask, host = ip & hostMask;
  if (!mask || hostMask < 3 || (hostMask & (hostMask + 1)) || !usableEthernetAddress(profile.ip) || !host || host == hostMask) return false;
  const uint32_t gateway = ethernetAddressBits(profile.gateway), gatewayHost = gateway & hostMask;
  return (!gateway || (usableEthernetAddress(profile.gateway) && gateway != ip &&
            (gateway & mask) == (ip & mask) && gatewayHost && gatewayHost != hostMask)) &&
         (!ethernetAddressBits(profile.dns) || usableEthernetAddress(profile.dns));
}

static String encodeEthernetProfile(const EthernetProfile &profile) {
  if (!ethernetAddressBits(profile.ip)) return "dhcp";
  return String("manual,") + profile.ip.toString() + ',' + profile.subnet.toString() + ',' +
         profile.gateway.toString() + ',' + profile.dns.toString();
}

static bool persistEthernetProfile(const EthernetProfile &profile) {
  if (!preferences.begin(SETTINGS_NAMESPACE, false)) return false;
  const String encoded = encodeEthernetProfile(profile);
  const bool saved = preferences.putString(ETHERNET_PROFILE_KEY, encoded) == encoded.length() &&
                     preferences.getString(ETHERNET_PROFILE_KEY, "") == encoded;
  preferences.end();
  return saved;
}

static bool applyEthernetProfile(const EthernetProfile &profile) {
  const bool stationProfile = WifiProfileJournal::ownsRadio() && !savedHotspot.enabled; // Keep a fallback lease's global DNS slots intact during a wired trial.
  return ETH.config(profile.ip, profile.gateway, profile.subnet, stationProfile ? IPAddress() : profile.dns); // The selected uplink restores its own resolver below.
}

String ethernetSettingsJson() {
  const EthernetProfile &profile = savedEthernetProfile;
  const bool manual = ethernetAddressBits(profile.ip) != 0;
  return String("{\"mode\":\"") + (manual ? "manual" : "dhcp") +
         "\",\"ip\":\"" + (manual ? profile.ip.toString() : String()) +
         "\",\"subnet\":\"" + (manual ? profile.subnet.toString() : String()) +
         "\",\"gateway\":\"" + (ethernetAddressBits(profile.gateway) ? profile.gateway.toString() : String()) +
         "\",\"dns\":\"" + (ethernetAddressBits(profile.dns) ? profile.dns.toString() : String()) + "\"}";
}

const char *ethernetConfigurationState() { return ethernetProfileChange; }

bool stageEthernetConfiguration(const String &encoded, String &error) {
  if (settingsNetworkSavePending()) { error = "The previous network setting is still saving."; return false; } // Serialize wired profile changes with the card save.
  EthernetProfile requested;
  if (!parseEthernetProfile(encoded, requested)) {
    error = "Enter a valid address, subnet mask, gateway and DNS server.";
    return false;
  }
  if (encodeEthernetProfile(requested) == encodeEthernetProfile(savedEthernetProfile)) {
    ethernetProfileChange = "unchanged";
    return true;
  }
  if (!ethernetStarted || !ETH.linkUp() || (!wifiOnline && !wifiHotspotOnline() && !(ethernetStationIdle && controllerConfig.wifiSsid[0]))) {
    error = "Connect Ethernet and keep Wi-Fi or the hotspot available while changing the wired address.";
    return false;
  }
  pendingEthernetProfile = requested;
  ethernetApplyMs = millis() + 1500UL;
  ethernetProfileChange = "scheduled";
  return true;
}

static void restoreEthernetProfile() {
  const bool restored = applyEthernetProfile(savedEthernetProfile);
  ethernetTrialStartedMs = ethernetAddressReadyMs = 0;
  ethernetProfileChange = restored ? "restored" : "restore-failed";
  if (externalNetworkTrial.load() == 1) externalNetworkTrial.store(3); // Report a failed full-file network trial to its coordinator.
  logEvent("warning", "ethernet", restored ? "Previous wired settings restored" : "Wired settings recovery failed; previous profile retained for restart");
}

static void serviceEthernetProfileTrial() {
  const uint32_t now = millis();
  if (ethernetApplyMs && static_cast<int32_t>(now - ethernetApplyMs) >= 0) {
    if (ETH.linkUp() && !wifiOnline && !wifiHotspotOnline() && controllerConfig.wifiSsid[0] && now - ethernetApplyMs < ETHERNET_PROFILE_TRIAL_MS) return; // Wake the saved recovery station before applying a wired edit.
    ethernetApplyMs = 0;
    if ((!wifiOnline && !wifiHotspotOnline()) || !ETH.linkUp()) {
      ethernetProfileChange = "restored";
      if (externalNetworkTrial.load() == 1) externalNetworkTrial.store(3); // Tell a full-file edit that its wired trial could not start.
      return;
    }
    ethernetTrialStartedMs = now;
    if (!applyEthernetProfile(pendingEthernetProfile)) restoreEthernetProfile();
    return;
  }
  if (!ethernetTrialStartedMs) return;
  const uint32_t requestedIp = ethernetAddressBits(pendingEthernetProfile.ip);
  if ((!wifiOnline && !wifiHotspotOnline()) || now - ethernetTrialStartedMs >= ETHERNET_PROFILE_TRIAL_MS) {
    restoreEthernetProfile();
  } else if (ethernetOnline && (!requestedIp || ETH.localIP() == pendingEthernetProfile.ip)) {
    if (!ethernetAddressReadyMs) ethernetAddressReadyMs = now;
    if (now - ethernetAddressReadyMs >= 3000UL) {
      if (settingsHasUnifiedGeneration()) { ethernetBeforeCardSave = savedEthernetProfile; savedEthernetProfile = pendingEthernetProfile; ethernetTrialStartedMs = ethernetAddressReadyMs = 0; ethernetProfileChange = "saving"; if (externalNetworkTrial.load() == 1) externalNetworkTrial.store(2); else ethernetCardSavePending.store(true, std::memory_order_release); return; } // Report a full-file trial or hand the wired profile to the shared card save.
      if (!persistEthernetProfile(pendingEthernetProfile)) {
        restoreEthernetProfile();
        return;
      }
      savedEthernetProfile = pendingEthernetProfile;
      ethernetTrialStartedMs = ethernetAddressReadyMs = 0;
      ethernetProfileChange = "saved";
      logEvent("info", "ethernet", String("Wired settings saved at ") + ETH.localIP().toString());
    }
  } else {
    ethernetAddressReadyMs = 0;
  }
}

void serviceUnifiedEthernetSave() { // Publish a completed wired trial from the web task without blocking the control loop.
  static bool completed = false, saved = false; // Retain the result if the control boundary is briefly busy.
  if (!ethernetCardSavePending.load(std::memory_order_acquire)) return; // Leave ordinary network service untouched when no card save is pending.
  if (!completed) { String error; saved = saveCurrentSettingsToCard(error); completed = true; } // Save the complete configuration once, including the trialed Ethernet profile.
  if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) return; // Keep the result pending until the network owner can be updated safely.
  if (saved) ethernetProfileChange = "saved"; else { savedEthernetProfile = ethernetBeforeCardSave; restoreEthernetProfile(); } // Retain the new profile only when its card generation was confirmed.
  completed = false; ethernetCardSavePending.store(false, std::memory_order_release); xSemaphoreGiveRecursive(stateMutex); // Release the wired transaction after updating its final state.
}

bool wifiHotspotOnline() { return hotspotOnline && WiFi.AP.started(); }
static bool hotspotWiredRouteReady() {
  return ethernetOnline && !ethernetConfigurationChangePending() &&
      uint32_t(ETH.gatewayIP()) && ETH.isDefault();
}

static void fetchWiredProbe(WiredProbeResult &result, struct ifreq &interface);
static void fetchWiredProbe(WiredProbeResult &result, struct ifreq &interface) {
  esp_http_client_config_t config{};
  // This public sample uses no credentials and its response body is discarded.
  char url[80];
  snprintf(url, sizeof(url), "http://speed.cloudflare.com/__down?bytes=%u", static_cast<unsigned>(result.targetBytes));
  config.url = result.googleMedia ? "http://www.gstatic.com/webp/gallery/1.png" : url;
  config.if_name = &interface;
  if (result.googleMedia) config.addr_type = HTTP_ADDR_TYPE_INET;
  config.disable_auto_redirect = true;
  config.max_authorization_retries = -1;
  const bool shortProbe = result.targetBytes == WIRED_PROBE_BYTES;
  const int socketTimeoutMs = shortProbe ? 3000 : 8000;
  const uint32_t bodyBudgetMs = shortProbe ? WIRED_PROBE_READ_BUDGET_MS : 35000;
  config.timeout_ms = socketTimeoutMs;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    result.state = "client-unavailable";
    result.error = ESP_ERR_NO_MEM;
    return;
  }
  result.state = "connect-failed";
  if (result.googleMedia) result.error = esp_http_client_set_header(client, "Accept-Encoding", "identity");
  if (result.error == ESP_OK) result.error = esp_http_client_open(client, 0);
  if (result.error == ESP_OK) {
    sockaddr_in peer{};
    socklen_t addressLength = sizeof(peer);
    const int fd = esp_http_client_get_socket(client);
    if (fd >= 0 && getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &addressLength) == 0 && peer.sin_family == AF_INET)
      inet_ntop(AF_INET, &peer.sin_addr, result.peerIpv4, sizeof(result.peerIpv4));
    const int64_t headerResult = esp_http_client_fetch_headers(client);
    result.headerMs = millis() - result.startedMs;
    result.httpStatus = esp_http_client_get_status_code(client);
    if (headerResult < 0 || result.httpStatus != 200) {
      result.state = result.httpStatus <= 0 ? "headers-unavailable" : "unexpected-response";
      result.error = headerResult == -ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : ESP_FAIL;
    } else if (result.googleMedia && headerResult != WIRED_MEDIA_BYTES) {
      result.state = "unexpected-length";
      result.error = ESP_FAIL;
    } else {
      const uint32_t bodyStarted = millis();
      uint32_t lastRead = bodyStarted;
      result.state = "incomplete";
      result.error = ESP_FAIL;
      char buffer[1024];
      mbedtls_sha256_context hash{};
      if (result.googleMedia) mbedtls_sha256_init(&hash);
      bool hashOk = !result.googleMedia || mbedtls_sha256_starts(&hash, 0) == 0;
      while (result.bytes < result.targetBytes) {
        if (!hashOk) break;
        const uint32_t elapsed = millis() - bodyStarted;
        if (elapsed >= bodyBudgetMs) {
          result.error = ESP_ERR_TIMEOUT;
          break;
        }
        const uint32_t remaining = result.targetBytes - result.bytes;
        esp_http_client_set_timeout_ms(client, min(static_cast<uint32_t>(socketTimeoutMs), bodyBudgetMs - elapsed));
        const int received = esp_http_client_read(client, buffer, min(remaining, static_cast<uint32_t>(sizeof(buffer))));
        const uint32_t sampled = millis();
        result.longestBodyGapMs = max(result.longestBodyGapMs, sampled - lastRead);
        lastRead = sampled;
        if (received <= 0) {
          if (received == -ESP_ERR_HTTP_EAGAIN) result.error = ESP_ERR_TIMEOUT;
          break;
        }
        result.bytes += static_cast<uint32_t>(received);
        if (result.googleMedia) hashOk = mbedtls_sha256_update(&hash, reinterpret_cast<const uint8_t *>(buffer), received) == 0;
      }
      result.bodyMs = millis() - bodyStarted;
      if (result.bytes == result.targetBytes && hashOk) {
        uint8_t digest[32];
        hashOk = !result.googleMedia || mbedtls_sha256_finish(&hash, digest) == 0;
        if (hashOk) {
          const bool matches = !result.googleMedia || memcmp(digest, WIRED_MEDIA_SHA256, sizeof(digest)) == 0;
          result.state = matches ? "complete" : "unexpected-content";
          result.error = matches ? ESP_OK : ESP_FAIL;
        }
      }
      if (!hashOk) result.state = "hash-failed";
      if (result.googleMedia) mbedtls_sha256_free(&hash);
    }
  }
  result.socketError = esp_http_client_get_errno(client);
  esp_http_client_cleanup(client);
}

static void runWiredProbe(void *) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    WiredProbeResult result;
    portENTER_CRITICAL(&wiredProbeMux);
    result.targetBytes = wiredProbe.targetBytes;
    result.googleMedia = wiredProbe.googleMedia;
    result.station = wiredProbe.station; // Preserve the requested interface for this isolated worker run.
    portEXIT_CRITICAL(&wiredProbeMux);
    result.startedMs = millis();
    struct ifreq interface{};
    esp_netif_t *netif = result.station ? esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") : ETH.netif(); // Select the requested interface without altering the default route.
    const bool ready = result.station ? WiFi.STA.hasIP() : hotspotWiredRouteReady(); // Require the selected interface to have its corresponding route state.
    if (ready && netif && esp_netif_get_netif_impl_name(netif, interface.ifr_name) == ESP_OK) { // Bind the sample socket to the chosen interface.
      fetchWiredProbe(result, interface);
    } else {
      result.state = result.station ? "no-wifi-route" : "no-wired-route"; // Identify the unavailable path without claiming a throughput result.
      result.error = ESP_ERR_INVALID_STATE;
    }
    result.elapsedMs = millis() - result.startedMs;
    result.stackFreeBytes = uxTaskGetStackHighWaterMark(nullptr);
    portENTER_CRITICAL(&wiredProbeMux);
    wiredProbe = result;
    portEXIT_CRITICAL(&wiredProbeMux);
  }
}

static bool scheduleWiredProbe(uint32_t targetBytes, bool googleMedia, bool station = false) { // Reuse the single worker and its existing concurrent-run guard.
  if (!(station ? (wifiOnline && WiFi.STA.hasIP()) : hotspotWiredRouteReady()) || otaDiagnostics.updateActive) return false; // Do not sample a disconnected interface or compete with firmware upload.
  const uint32_t now = millis();
  portENTER_CRITICAL(&wiredProbeMux);
  const bool available = !wiredProbe.running;
  if (available) {
    wiredProbe = {};
    wiredProbe.targetBytes = targetBytes;
    wiredProbe.googleMedia = googleMedia;
    wiredProbe.station = station; // Record the requested interface before waking the shared worker.
    wiredProbe.state = "running";
    wiredProbe.startedMs = now;
    wiredProbe.running = true;
  }
  portEXIT_CRITICAL(&wiredProbeMux);
  if (!available) return false;
  if (wiredProbeWorker || xTaskCreatePinnedToCoreWithCaps(runWiredProbe, "wired-probe", 8192,
      nullptr, tskIDLE_PRIORITY + 1, &wiredProbeWorker, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
    xTaskNotifyGive(wiredProbeWorker);
    return true;
  }
  portENTER_CRITICAL(&wiredProbeMux);
  wiredProbe.state = "task-unavailable";
  wiredProbe.error = ESP_ERR_NO_MEM;
  wiredProbe.running = false;
  portEXIT_CRITICAL(&wiredProbeMux);
  return false;
}

bool requestWiredInternetProbe(uint32_t targetBytes) {
  if (targetBytes != WIRED_PROBE_BYTES && targetBytes != 256 * 1024 && targetBytes != 1024 * 1024) return false;
  return scheduleWiredProbe(targetBytes, false);
}

bool requestWifiInternetProbe(uint32_t targetBytes) { // Retain the same bounded sizes as the established Ethernet test.
  if (targetBytes != WIRED_PROBE_BYTES && targetBytes != 256 * 1024 && targetBytes != 1024 * 1024) return false; // Reject unbounded data use.
  return scheduleWiredProbe(targetBytes, false, true); // Bind this measurement to the station without changing network configuration.
}

bool requestWiredMediaProbe() { return scheduleWiredProbe(WIRED_MEDIA_BYTES, true); }

String wiredProbeJson() {
  portENTER_CRITICAL(&wiredProbeMux);
  const WiredProbeResult result = wiredProbe;
  portEXIT_CRITICAL(&wiredProbeMux);
  const uint32_t rate = result.bodyMs ? static_cast<uint32_t>((static_cast<uint64_t>(result.bytes) * 8000) / result.bodyMs) : 0;
  return String("{\"state\":\"") + result.state + "\",\"interface\":\"" + (result.station ? "wifi" : "ethernet") + "\",\"started_ms\":" + result.startedMs + // Report which path actually ran while retaining the existing health key.
      ",\"target\":\"" + (result.googleMedia ? "google-media" : "cloudflare") + "\",\"peer_ipv4\":" +
      (result.peerIpv4[0] ? String("\"") + result.peerIpv4 + '"' : String("null")) +
      ",\"elapsed_ms\":" + result.elapsedMs + ",\"body_ms\":" + result.bodyMs +
      ",\"target_bytes\":" + result.targetBytes + ",\"headers_ms\":" + result.headerMs +
      ",\"longest_body_gap_ms\":" + result.longestBodyGapMs +
      ",\"bytes\":" + result.bytes + ",\"payload_bps\":" + (rate ? String(rate) : String("null")) +
      ",\"http_status\":" + result.httpStatus + ",\"error\":" + static_cast<int>(result.error) +
      ",\"socket_errno\":" + result.socketError + ",\"stack_free_bytes\":" + result.stackFreeBytes +
      ",\"internal_heap_largest_bytes\":" + heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) + '}';
}

String wiredRouteJson() {
  const bool online = ethernetOnline;
  return String("{\"wired_is_default\":") + (online && ETH.isDefault() ? "true" : "false") +
      ",\"gateway\":\"" + (online ? ETH.gatewayIP().toString() : String()) +
      "\",\"dns\":\"" + (online ? ETH.dnsIP().toString() : String()) +
      "\",\"subnet\":\"" + (online ? ETH.subnetMask().toString() : String()) +
      "\",\"link_mbps\":" + (online ? String(ETH.linkSpeed()) : String("null")) +
      ",\"ntp_synchronized\":" + (networkTimeSeen ? "true" : "false") + '}';
}

bool wifiHotspotForwarding() {
  if (!wifiHotspotOnline() || !hotspotForwarding || !hotspotWiredRouteReady()) return false;
  const IPAddress dns = ETH.dnsIP();
  return dns.type() == IPv4 && usableEthernetAddress(dns) && dns == hotspotDns;
}
bool wifiHotspotEnabled() { return savedHotspot.enabled != 0; }
bool wifiHotspotPasswordSet() { return savedHotspot.password[0] != '\0'; }
const char *wifiHotspotName() { return savedHotspot.ssid; }
int wifiHotspotChannel() { return savedHotspot.channel; }
const char *wifiHotspotConfigurationState() { return hotspotProfileChange; }

// Arduino provides the driver settings only at initialization, including for
// the temporary station-mode channel survey preceding a saved hotspot start.
static constexpr int HOTSPOT_DYNAMIC_TX_LIMIT = 16;
static int lastInitDynamicTxLimit = -1;
extern "C" {
  esp_err_t __real_esp_wifi_init(const wifi_init_config_t *config);
  esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t *config);
}
extern "C" esp_err_t __wrap_esp_wifi_init(const wifi_init_config_t *config) {
  if (!config) return __real_esp_wifi_init(config);
  wifi_init_config_t selected = *config;
  if (wifiStationPaused() && selected.tx_buf_type == 1 &&
      selected.dynamic_tx_buf_num > HOTSPOT_DYNAMIC_TX_LIMIT && selected.dynamic_tx_buf_num <= 128) {
    selected.dynamic_tx_buf_num = HOTSPOT_DYNAMIC_TX_LIMIT;
  }
  const esp_err_t result = __real_esp_wifi_init(&selected);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&hotspotRadioEventsMux);
    lastInitDynamicTxLimit = selected.tx_buf_type == 1 ? selected.dynamic_tx_buf_num : -1;
    portEXIT_CRITICAL(&hotspotRadioEventsMux);
  }
  return result;
}

static String hotspotClientsJson(esp_netif_t *netif) {
  wifi_sta_list_t stations{};
  if (!netif || esp_wifi_ap_get_sta_list(&stations) != ESP_OK) return "null";
  esp_netif_pair_mac_ip_t addresses[sizeof(stations.sta) / sizeof(stations.sta[0])]{};
  const size_t count = min(static_cast<size_t>(stations.num), sizeof(addresses) / sizeof(addresses[0]));
  for (size_t index = 0; index < count; ++index) memcpy(addresses[index].mac, stations.sta[index].mac, sizeof(addresses[index].mac));
  if (count) esp_netif_dhcps_get_clients_by_mac(netif, static_cast<int>(count), addresses);
  String output = "[";
  for (size_t index = 0; index < count; ++index) {
    if (index) output += ',';
    output += String("{\"rssi_dbm\":") + static_cast<int>(stations.sta[index].rssi) +
        ",\"phy_11n\":" + (stations.sta[index].phy_11n ? "true" : "false") + ",\"dhcp_ipv4\":";
    output += addresses[index].ip.addr ? String('\"') + IPAddress(addresses[index].ip.addr).toString() + '\"' : String("null");
    output += '}';
  }
  return output + ']';
}

String wifiHotspotRadioJson() {
  const HotspotRadioEvents events = readHotspotRadioEvents();
  portENTER_CRITICAL(&hotspotRadioEventsMux);
  const uint32_t dropped = networkEventsDropped;
  const int dynamicTxLimit = lastInitDynamicTxLimit;
  portEXIT_CRITICAL(&hotspotRadioEventsMux);
  const bool online = wifiHotspotOnline();
  esp_netif_t *netif = WiFi.AP.started() ? WiFi.AP.netif() : nullptr;
  esp_netif_dhcp_status_t dhcpStatus;
  const bool dhcpKnown = netif && esp_netif_dhcps_get_status(netif, &dhcpStatus) == ESP_OK;
  uint8_t offerEnabled = 0;
  const bool offerKnown = netif && esp_netif_dhcps_option(netif, ESP_NETIF_OP_GET, ESP_NETIF_DOMAIN_NAME_SERVER,
      &offerEnabled, sizeof(offerEnabled)) == ESP_OK;
  uint8_t channel = 0;
  wifi_second_chan_t secondary;
  wifi_bandwidth_t bandwidth;
  int8_t txPowerQuarterDbm = 0;
  const bool channelKnown = online && esp_wifi_get_channel(&channel, &secondary) == ESP_OK;
  const bool bandwidthKnown = online && esp_wifi_get_bandwidth(WIFI_IF_AP, &bandwidth) == ESP_OK;
  const bool powerKnown = online && esp_wifi_get_max_tx_power(&txPowerQuarterDbm) == ESP_OK;
  return String("{\"stop_events\":") + events.stops + ",\"client_joins\":" + events.clientJoins +
      ",\"client_disconnects\":" + events.clientDisconnects +
      ",\"start_events\":" + events.starts + ",\"last_start_ms\":" + (events.starts ? String(events.lastStartMs) : String("null")) +
      ",\"last_stop_ms\":" + (events.stops ? String(events.lastStopMs) : String("null")) +
      ",\"last_client_join_ms\":" + (events.clientJoins ? String(events.lastClientJoinMs) : String("null")) +
      ",\"last_client_disconnect_ms\":" + (events.clientDisconnects ? String(events.lastClientDisconnectMs) : String("null")) +
      ",\"last_client_disconnect_code\":" + (events.clientDisconnects ? String(events.lastClientDisconnectCode) : String("null")) +
      ",\"setup_failure\":" + (hotspotLastSetupFailure ? String('\"') + hotspotLastSetupFailure + '\"' : String("null")) +
      ",\"network_events_dropped\":" + dropped +
      ",\"last_init_dynamic_tx_limit\":" + (dynamicTxLimit >= 0 ? String(dynamicTxLimit) : String("null")) +
      ",\"dhcp_running\":" + (dhcpKnown ? (dhcpStatus == ESP_NETIF_DHCP_STARTED ? "true" : "false") : "null") +
      ",\"dhcp_dns_offered\":" + (offerKnown ? (offerEnabled ? "true" : "false") : "null") +
      ",\"dhcp_reported_dns\":" + (netif ? String('"') + WiFi.AP.dnsIP().toString() + '"' : String("null")) +
      ",\"leases_issued\":" + events.leasesIssued + ",\"last_lease_ms\":" + (events.leasesIssued ? String(events.lastLeaseMs) : String("null")) +
      ",\"dhcp_dns\":" + (online && uint32_t(hotspotDns) ? String('\"') + hotspotDns.toString() + '\"' : String("null")) +
      ",\"clients\":" + hotspotClientsJson(netif) +
      ",\"channel\":" + (channelKnown ? String(channel) : String("null")) +
      ",\"channel_preference\":" + savedHotspot.channel + ",\"channel_survey\":\"" + hotspotSurveyResult +
      "\",\"survey_networks_scored\":" + hotspotSurveyNetworks + ",\"scores_1_6_11\":[" +
      hotspotChannelScores[0] + ',' + hotspotChannelScores[1] + ',' + hotspotChannelScores[2] + ']' +
      ",\"tx_power_limit_dbm\":" + (powerKnown ? String(txPowerQuarterDbm / 4.0f, 2) : String("null")) +
      ",\"configured_bandwidth_mhz\":" + (bandwidthKnown ? (bandwidth == WIFI_BW_HT20 ? "20" : "40") : "null") + '}';
}

static bool validHotspotChannel(int channel) { return channel >= 0 && channel <= 11; }

static uint8_t savedChannelNibble(Preferences &storage, uint8_t bank) {
  return (storage.getUShort(HOTSPOT_CHANNELS_KEY, UINT16_MAX) >> (4 * bank)) & 0x0f;
}

static bool validHotspotProfile(const HotspotProfile &profile) {
  const size_t nameLength = strnlen(profile.ssid, sizeof(profile.ssid));
  const size_t passwordLength = strnlen(profile.password, sizeof(profile.password));
  return validHotspotChannel(profile.channel) &&
         profile.enabled <= 1 && nameLength < sizeof(profile.ssid) &&
         passwordLength < sizeof(profile.password) && (!passwordLength || passwordLength >= 8) &&
         (!profile.enabled || (nameLength && passwordLength));
}

static bool writeHotspotByte(Preferences &storage, const char *key, uint8_t value) {
  if (storage.getUChar(key, 255) == value) return true;
  return storage.putUChar(key, value) == 1 && storage.getUChar(key, 255) == value;
}

// The canonical SmartSolar identity superseded these optional legacy strings.
// A successful read into a single byte proves that the retired value is empty.
static bool reclaimEmptyRetiredSettings(Preferences &storage) {
  SmartSolar30PersistedRecord identity{};
  if (storage.getBytesLength("SmartSolar30") != sizeof(identity) ||
      storage.getBytes("SmartSolar30", &identity, sizeof(identity)) != sizeof(identity) ||
      !memchr(identity.SmartSolar30_bluetooth_address, 0, sizeof(identity.SmartSolar30_bluetooth_address)) ||
      !memchr(identity.SmartSolar30_bluetooth_key, 0, sizeof(identity.SmartSolar30_bluetooth_key)) ||
      !memchr(identity.SmartSolar30_ve_direct_serial, 0, sizeof(identity.SmartSolar30_ve_direct_serial))) return false;
  bool reclaimed = false;
  for (size_t index = 0; index < SMARTSOLAR30_COUNT; ++index) {
    for (const char *suffix : {"mac", "key", "ser"}) {
      char key[16], empty[1] = {'?'};
      snprintf(key, sizeof(key), "solar%u_%s", static_cast<unsigned>(index), suffix);
      if (storage.getType(key) == PT_STR && storage.getString(key, empty, sizeof(empty)) == 1 &&
          empty[0] == 0 && storage.remove(key)) reclaimed = true;
    }
  }
  return reclaimed;
}

static bool readHotspotSelection(Preferences &storage, uint8_t selection, HotspotProfile &profile) {
  const uint8_t bank = selection >> 1;
  if (bank > 2) return false;
  HotspotProfile value{};
  const char *key = HOTSPOT_CREDENTIAL_KEYS[bank];
  if (!bank) {
    if (storage.isKey(key) && (storage.getBytesLength(key) != LEGACY_HOTSPOT_PROFILE_BYTES ||
        storage.getBytes(key, &value, LEGACY_HOTSPOT_PROFILE_BYTES) != LEGACY_HOTSPOT_PROFILE_BYTES || !validHotspotProfile(value))) return false;
  } else {
    uint8_t bytes[1 + 32 + 63];
    const size_t length = storage.getBytesLength(key);
    if (!length || length > sizeof(bytes) || storage.getBytes(key, bytes, length) != length) return false;
    const size_t nameLength = bytes[0];
    if (nameLength > 32 || nameLength + 1 > length || length - nameLength - 1 > 63 || memchr(bytes + 1, 0, length - 1)) return false;
    memcpy(value.ssid, bytes + 1, nameLength);
    memcpy(value.password, bytes + 1 + nameLength, length - nameLength - 1);
    if (storage.isKey(HOTSPOT_CHANNEL_KEYS[bank])) value.channel = storage.getUChar(HOTSPOT_CHANNEL_KEYS[bank], 255);
  }
  value.enabled = selection & 1;
  if (hotspotRadioPreferences.bank[bank] != 255) value.channel = hotspotRadioPreferences.bank[bank];
  const uint8_t storedChannel = savedChannelNibble(storage, bank);
  if (validHotspotChannel(storedChannel)) value.channel = storedChannel;
  if (!validHotspotProfile(value)) return false;
  profile = value;
  return true;
}

static bool readCommittedHotspot(Preferences &storage, uint8_t &selection, HotspotProfile &profile) {
  if (storage.isKey(HOTSPOT_PREVIOUS_KEY)) selection = storage.getUChar(HOTSPOT_PREVIOUS_KEY, 255);
  else if (storage.isKey(HOTSPOT_SELECTION_KEY)) selection = storage.getUChar(HOTSPOT_SELECTION_KEY, 255);
  else {
    HotspotProfile legacy{};
    if (storage.isKey(HOTSPOT_PROFILE_KEY) && (storage.getBytesLength(HOTSPOT_PROFILE_KEY) != LEGACY_HOTSPOT_PROFILE_BYTES ||
        storage.getBytes(HOTSPOT_PROFILE_KEY, &legacy, LEGACY_HOTSPOT_PROFILE_BYTES) != LEGACY_HOTSPOT_PROFILE_BYTES || !validHotspotProfile(legacy))) return false;
    selection = legacy.enabled;
    if (hotspotRadioPreferences.bank[0] != 255) legacy.channel = hotspotRadioPreferences.bank[0];
    const uint8_t storedChannel = savedChannelNibble(storage, 0);
    if (validHotspotChannel(storedChannel)) legacy.channel = storedChannel;
    profile = legacy;
    return true;
  }
  return readHotspotSelection(storage, selection, profile);
}

static bool sameHotspotCredentials(const HotspotProfile &first, const HotspotProfile &second) {
  return !strcmp(first.ssid, second.ssid) && !strcmp(first.password, second.password);
}

static bool reserveHotspotChannelSetting(Preferences &storage) {
  bool reserved = storage.isKey(HOTSPOT_CHANNELS_KEY);
  if (reserved && storage.getType(HOTSPOT_CHANNELS_KEY) != PT_U16) return false;
  auto initialize = [&]() {
    return storage.putUShort(HOTSPOT_CHANNELS_KEY, UINT16_MAX) == sizeof(uint16_t) &&
           storage.getUShort(HOTSPOT_CHANNELS_KEY, 0) == UINT16_MAX;
  };
  nvs_stats_t capacity{};
  if (nvs_get_stats("nvs", &capacity) != ESP_OK) return false;
  const size_t needed = reserved ? 1 : 2;
  if (capacity.available_entries < needed && reclaimEmptyRetiredSettings(storage) &&
      nvs_get_stats("nvs", &capacity) != ESP_OK) return false;
  if (capacity.available_entries >= needed) return reserved || initialize();
  // On a full installation, retire only an exact, recoverable duplicate of the
  // selected bank. No distinct profile, rollback guard or pending trial is touched.
  const uint8_t selection = storage.getUChar(HOTSPOT_SELECTION_KEY, 255);
  HotspotProfile active{}, legacy{};
  if (selection < 2 || selection > 5 || storage.isKey(HOTSPOT_PREVIOUS_KEY) || storage.isKey(HOTSPOT_TRIAL_KEY) ||
      !readHotspotSelection(storage, selection, active) || storage.getBytesLength(HOTSPOT_PROFILE_KEY) != LEGACY_HOTSPOT_PROFILE_BYTES ||
      storage.getBytes(HOTSPOT_PROFILE_KEY, &legacy, LEGACY_HOTSPOT_PROFILE_BYTES) != LEGACY_HOTSPOT_PROFILE_BYTES ||
      memcmp(&legacy, &active, LEGACY_HOTSPOT_PROFILE_BYTES) || !storage.remove(HOTSPOT_PROFILE_KEY)) return false;
  return reserved || initialize();
}

static bool saveHotspotBankChannel(Preferences &storage, uint8_t bank, uint8_t channel) {
  if (bank > 3 || !validHotspotChannel(channel)) return false;
  if (!reserveHotspotChannelSetting(storage)) return false;
  const unsigned shift = 4 * bank;
  const uint16_t previous = storage.getUShort(HOTSPOT_CHANNELS_KEY, UINT16_MAX);
  const uint16_t next = (previous & ~(0x0fu << shift)) | (uint16_t(channel) << shift);
  return next == previous || (storage.putUShort(HOTSPOT_CHANNELS_KEY, next) == sizeof(next) &&
      storage.getUShort(HOTSPOT_CHANNELS_KEY, UINT16_MAX) == next);
}

static bool prepareHotspotSelection(Preferences &storage, const HotspotProfile &profile, uint8_t &selection) {
  HotspotProfile current{};
  uint8_t previous;
  if (!validHotspotProfile(profile) || !readCommittedHotspot(storage, previous, current)) return false;
  uint8_t bank = previous >> 1;
  if (!sameHotspotCredentials(current, profile) || current.channel != profile.channel) {
    bank = bank == 1 ? 2 : 1;
    const size_t nameLength = strlen(profile.ssid), passLength = strlen(profile.password);
    uint8_t bytes[1 + 32 + 63];
    bytes[0] = nameLength;
    memcpy(bytes + 1, profile.ssid, nameLength);
    memcpy(bytes + 1 + nameLength, profile.password, passLength);
    const size_t length = 1 + nameLength + passLength;
    HotspotProfile readback{};
    const uint8_t candidate = (bank << 1) | profile.enabled;
    if (!readHotspotSelection(storage, candidate, readback) || !sameHotspotCredentials(profile, readback)) {
      if (storage.putBytes(HOTSPOT_CREDENTIAL_KEYS[bank], bytes, length) != length) return false;
    }
    // Only change an inactive bank before the existing NVS transaction commits its identity.
    if (!readHotspotSelection(storage, candidate, readback) ||
        (readback.channel != profile.channel && !saveHotspotBankChannel(storage, bank, profile.channel))) return false;
    if (!readHotspotSelection(storage, candidate, readback) || !sameHotspotCredentials(profile, readback) ||
        readback.channel != profile.channel) return false;
  }
  selection = (bank << 1) | profile.enabled;
  // A checked guard keeps the previous role effective through any interrupted write or reset.
  return writeHotspotByte(storage, HOTSPOT_PREVIOUS_KEY, previous) && writeHotspotByte(storage, HOTSPOT_SELECTION_KEY, selection);
}

static bool storeHotspotModeTrial(const HotspotModeTrial &trial) {
  Preferences storage;
  if (!storage.begin(SETTINGS_NAMESPACE, false) || storage.isKey(HOTSPOT_TRIAL_KEY)) return false;
  uint8_t selection;
  if (!prepareHotspotSelection(storage, trial.requested, selection)) return false;
  const uint8_t trialTag=0x40; // Record the ordinary network trial in the existing marker byte before restarting.
  const bool verified = writeHotspotByte(storage, HOTSPOT_TRIAL_KEY, trialTag | selection); // Existing role and credential selectors keep their original interpretation.
  if (!verified && storage.isKey(HOTSPOT_TRIAL_KEY) && !storage.remove(HOTSPOT_TRIAL_KEY)) retainedHotspotTrial = HOTSPOT_TRIAL_ACTIVE;
  return verified;
}

static void beginHotspotModeTrial() {
  hotspotTrialNeedsPhone=false; // Older requests and ordinary wired installations retain the original acceptance rules.
  const bool interrupted = retainedHotspotTrial == HOTSPOT_TRIAL_ACTIVE && esp_reset_reason() != ESP_RST_POWERON;
  retainedHotspotTrial = 0;
  if (interrupted) hotspotProfileChange = "restored";
  Preferences storage;
  if (!storage.begin(SETTINGS_NAMESPACE, false)) {
    hotspotLastSetupFailure = "mode storage open";
    return;
  }
  if (!storage.isKey(HOTSPOT_TRIAL_KEY)) {
    if (storage.isKey(HOTSPOT_PREVIOUS_KEY)) {
      const uint8_t previous = storage.getUChar(HOTSPOT_PREVIOUS_KEY, 255);
      if (previous > 5 || !writeHotspotByte(storage, HOTSPOT_SELECTION_KEY, previous) || !storage.remove(HOTSPOT_PREVIOUS_KEY))
        hotspotLastSetupFailure = "mode rollback cleanup";
      hotspotProfileChange = "restored";
    }
    return;
  }
  HotspotModeTrial trial{};
  const auto type = storage.getType(HOTSPOT_TRIAL_KEY);
  bool prepared = false;
  if (type == PT_U8) {
    const uint8_t request = storage.getUChar(HOTSPOT_TRIAL_KEY, 255);
    if (request <= 1) { // v2.5.2 stored the role without a credential selector.
      trial.revision = 1;
      trial.requested = savedHotspot;
      trial.requested.enabled = request;
    } else if ((request >= 0x40 && request <= 0x45) || (request>=0x48 && request<=0x4d)) { // Accept both historical selectors and the new connector-specific trial tag.
      hotspotTrialNeedsPhone=(request&0x08)!=0; // Restore the requirement even when the microSD worker has not started.
      const uint8_t selection = request & 7;
      prepared = storage.isKey(HOTSPOT_PREVIOUS_KEY) && storage.getUChar(HOTSPOT_SELECTION_KEY, 255) == selection &&
                 readHotspotSelection(storage, selection, trial.requested);
      if (prepared) trial.revision = 1;
    }
  } else if (type == PT_BLOB && storage.getBytesLength(HOTSPOT_TRIAL_KEY) == LEGACY_HOTSPOT_TRIAL_BYTES) {
    if (storage.getBytes(HOTSPOT_TRIAL_KEY, &trial, LEGACY_HOTSPOT_TRIAL_BYTES) != LEGACY_HOTSPOT_TRIAL_BYTES) trial.revision = 0;
  }
  // A reset after removal reloads the canonical profile. Erasing the trial first also frees its NVS entries for confirmation.
  if (!storage.remove(HOTSPOT_TRIAL_KEY) || storage.isKey(HOTSPOT_TRIAL_KEY)) {
    retainedHotspotTrial = HOTSPOT_TRIAL_ACTIVE;
    hotspotLastSetupFailure = "mode request removal";
    hotspotProfileChange = "restored";
    return;
  }
  if (interrupted || trial.revision != 1 || trial.attempted != 0 || !validHotspotProfile(trial.requested)) {
    hotspotLastSetupFailure = "mode request invalid or interrupted";
    hotspotProfileChange = "restored";
    return;
  }
  uint8_t selection;
  if (!prepared && !prepareHotspotSelection(storage, trial.requested, selection)) {
    hotspotLastSetupFailure = "mode selection staging";
    hotspotProfileChange = "restored";
    return;
  }
  retainedHotspotTrial = HOTSPOT_TRIAL_ACTIVE;
  savedHotspot = trial.requested;
  hotspotBootTrial = true;
  hotspotTrialStartedMs = millis();
  hotspotProfileChange = "checking";
  markCommissioningAction("wifi-mode-boot-trial");
}

bool stageHotspotConfiguration(bool enabled, const String &ssid, const String &password, int channel, bool restart, String &error) {
  if (wifiConfigurationChangePending() || ethernetConfigurationChangePending() ||
      hotspotConfigurationChangePending() || otaDiagnostics.updateActive) {
    error = "Another network or firmware update is in progress.";
    return false;
  }
  if (ssid.length() >= sizeof(savedHotspot.ssid) || password.length() >= sizeof(savedHotspot.password)) {
    error = "Use up to 32 bytes for the hotspot name and 8 to 63 characters for the password.";
    return false;
  }
  for (size_t i = 0; i < password.length(); ++i) {
    if (password[i] < ' ' || password[i] > '~') {
      error = "Use printable ASCII characters in the hotspot password.";
      return false;
    }
  }
  HotspotProfile requested = savedHotspot;
  if (!validHotspotChannel(channel)) {
    error = "Choose Auto or a Wi-Fi channel from 1 to 11.";
    return false;
  }
  requested.channel = channel;
  requested.enabled = enabled;
  memset(requested.ssid, 0, sizeof(requested.ssid));
  strlcpy(requested.ssid, ssid.c_str(), sizeof(requested.ssid));
  if (password.length()) {
    memset(requested.password, 0, sizeof(requested.password));
    strlcpy(requested.password, password.c_str(), sizeof(requested.password));
  }
  if (!validHotspotProfile(requested)) {
    error = "Choose a hotspot name and a password of 8 to 63 characters.";
    return false;
  }
  if (WifiProfileJournal::ownsRadio() && (settingsHasUnifiedGeneration() || WifiProfileJournal::current.sequence || enabled!=bool(savedHotspot.enabled))) { // Keep enrolled mode changes independent of NVS space.
    if (!memcmp(&requested,&savedHotspot,sizeof(requested))) return true; // Repeating a confirmed edit must not reboot.
    if (enabled!=bool(savedHotspot.enabled) && !restart) { error="Restart Solstice to apply this Wi-Fi change."; return false; } // Keep the normal UI confirmation for a role change.
    return WifiProfileJournal::mode(requested,error); // Save both identities and the rollback path before restarting.
  }
  const bool radioOnly = enabled == bool(savedHotspot.enabled) && sameHotspotCredentials(savedHotspot, requested);
  if (radioOnly && requested.channel != savedHotspot.channel) {
    Preferences storage;
    if (!storage.begin(SETTINGS_NAMESPACE, false) || !reserveHotspotChannelSetting(storage)) {
      error = "Wi-Fi settings storage is full. Your current channel is still in use.";
      return false;
    }
  }
  if (enabled != bool(savedHotspot.enabled) || (enabled && !requested.channel && savedHotspot.channel)) {
    if (!restart) { error = "Restart Solstice to apply this Wi-Fi change."; return false; }
    if (radioOnly) retainedAutoChannelRequest = HOTSPOT_AUTO_REQUEST;
    else if (!storeHotspotModeTrial({1, 0, requested})) { error = "The new Wi-Fi mode could not be saved."; return false; }
    hotspotProfileChange = "restarting";
    markCommissioningAction("wifi-mode-restart");
    hotspotRestartAtMs = millis() + 1500UL;
    return true;
  }
  if (!memcmp(&requested, &savedHotspot, sizeof(requested)) && (!enabled || wifiHotspotOnline())) {
    hotspotProfileChange = "unchanged";
    return true;
  }
  if (!radioOnly) {
    Preferences storage;
    uint8_t selection;
    if (!storage.begin(SETTINGS_NAMESPACE, false) || !prepareHotspotSelection(storage, requested, selection)) {
      error = "The hotspot settings could not be saved.";
      return false;
    }
  }
  pendingHotspot = requested;
  hotspotApplyMs = millis() + 1500UL;
  hotspotProfileChange = "scheduled";
  return true;
}

static bool persistHotspotProfile(const HotspotProfile &profile) {
  Preferences storage;
  if (!storage.begin(SETTINGS_NAMESPACE, false)) return false;
  HotspotProfile readback{};
  const uint8_t selection = storage.getUChar(HOTSPOT_SELECTION_KEY, 255);
  if (!readHotspotSelection(storage, selection, readback) || readback.enabled != profile.enabled || readback.channel != profile.channel ||
      !sameHotspotCredentials(profile, readback)) return false;
  // The selection and credentials are already verified. Confirmation needs an erase only, even with a full NVS page.
  return !storage.isKey(HOTSPOT_PREVIOUS_KEY) || (storage.remove(HOTSPOT_PREVIOUS_KEY) && !storage.isKey(HOTSPOT_PREVIOUS_KEY));
}

static bool persistHotspotChannelOnly(const HotspotProfile &profile) {
  Preferences storage;
  HotspotProfile current{};
  uint8_t selection;
  if (!storage.begin(SETTINGS_NAMESPACE, false) || !readCommittedHotspot(storage, selection, current) ||
      current.enabled != profile.enabled || !sameHotspotCredentials(current, profile)) return false;
  return current.channel == profile.channel || saveHotspotBankChannel(storage, selection >> 1, profile.channel);
}

static void serviceHotspotModeTrial(uint32_t now) {
  if (hotspotRestartAtMs) {
    if (static_cast<int32_t>(now - hotspotRestartAtMs) >= 0) ESP.restart();
    return;
  }
  if (!hotspotBootTrial) return;
  esp_netif_dhcp_status_t dhcp;
  const bool ready = savedHotspot.enabled ? wifiHotspotOnline() && WiFi.AP.netif() &&
      esp_netif_dhcps_get_status(WiFi.AP.netif(), &dhcp) == ESP_OK && dhcp == ESP_NETIF_DHCP_STARTED :
      WiFi.getMode() == WIFI_MODE_STA && (wifiOnline || (ethernetOnline && !hotspotTrialNeedsPhone)); // A powered Ethernet switch cannot confirm that the phone joined.
  if (!ready && now - hotspotTrialStartedMs < 45000UL) return;
  hotspotBootTrial = false;
  if (ready && persistHotspotProfile(savedHotspot)) {
    retainedHotspotTrial = 0;
    hotspotProfileChange = "saved";
    markCommissioningAction("wifi-mode-confirmed");
  } else {
    hotspotLastSetupFailure = ready ? "mode confirmation write" : "mode trial timeout";
    // The request was consumed on boot. Restart into the previous committed profile.
    hotspotProfileChange = "restoring";
    markCommissioningAction("wifi-mode-rollback");
    hotspotRestartAtMs = now + 1500UL;
  }
}

static void stopWifiHotspot() {
  if (WiFi.AP.started() && hotspotForwarding) WiFi.AP.enableNAPT(false);
  if (WiFi.getMode() & WIFI_MODE_AP) WiFi.AP.end();
  hotspotOnline = hotspotForwarding = false;
  hotspotDns = IPAddress();
}

static bool hotspotSubnetOverlaps(const IPAddress &address, const IPAddress &subnet) {
  const uint32_t commonMask = ethernetAddressBits(subnet) & ethernetAddressBits(HOTSPOT_SUBNET);
  return commonMask && (ethernetAddressBits(address) & commonMask) == (ethernetAddressBits(HOTSPOT_IP) & commonMask);
}

static bool wifiHotspotSubnetAvailable() {
  return !ethernetOnline || !hotspotSubnetOverlaps(ETH.localIP(), ETH.subnetMask());
}

static void scoreHotspotNeighbor(const wifi_ap_record_t &record) {
  if (record.primary < 1 || record.primary > 14) return;
  // About 3 dB doubles received power. Bound the sum for up to 48 records.
  const int powerStep = max(0, min(20, (int(record.rssi) + 96) / 3));
  const uint32_t power = 1UL << powerStep;
  const int secondary = record.second == WIFI_SECOND_CHAN_ABOVE ? record.primary + 4 :
                        record.second == WIFI_SECOND_CHAN_BELOW ? record.primary - 4 : 0;
  for (size_t i = 0; i < 3; ++i) {
    const int center = HOTSPOT_AUTO_CHANNELS[i];
    int overlap = max(0, 5 - abs(center - int(record.primary)));
    if (secondary > 0) overlap = min(5, overlap + max(0, 5 - abs(center - secondary)));
    hotspotChannelScores[i] += power * overlap;
  }
  ++hotspotSurveyNetworks;
}

static bool prepareAutomaticHotspotChannel(uint32_t now) {
  if (hotspotAutoChannel) return true;
  if (!hotspotSurveyDeadline) {
    wifi_scan_config_t scan{};
    scan.show_hidden = true;
    scan.scan_type = WIFI_SCAN_TYPE_PASSIVE;
    scan.scan_time.passive = 150; // Allow a full 100-TU beacon interval per channel.
    if (!(WiFi.getMode() & WIFI_MODE_AP) && WiFi.enableSTA(true) && esp_wifi_scan_start(&scan, false) == ESP_OK) {
      hotspotSurveyStatus = -1;
      hotspotSurveyDeadline = now + 5000UL;
      hotspotSurveyResult = "listening";
      return false;
    }
    hotspotSurveyResult = "start failed";
  } else {
    if (hotspotSurveyStatus < 0 && static_cast<int32_t>(now - hotspotSurveyDeadline) < 0) return false;
    if (hotspotSurveyStatus < 0) {
      esp_wifi_scan_stop();
      hotspotSurveyResult = "timed out";
    } else {
      uint16_t count = 0;
      hotspotSurveyResult = "scan failed";
      if (hotspotSurveyStatus == 0 && esp_wifi_scan_get_ap_num(&count) == ESP_OK) {
        wifi_ap_record_t record{};
        bool readAll = true;
        for (uint16_t i = 0; i < count && i < 48; ++i) {
          if (esp_wifi_scan_get_ap_record(&record) != ESP_OK) { readAll = false; break; }
          scoreHotspotNeighbor(record);
        }
        if (readAll) hotspotSurveyResult = hotspotSurveyNetworks ? "selected" : "empty";
      }
    }
    esp_wifi_clear_ap_list();
    hotspotSurveyDeadline = 0;
  }
  // Prefer the last confirmed channel on a tie or when no usable survey was obtained.
  size_t best = hotspotLastGoodChannel == 11 ? 2 : hotspotLastGoodChannel == 6 ? 1 : 0;
  if (!strcmp(hotspotSurveyResult, "selected")) {
    for (size_t i = 0; i < 3; ++i) if (hotspotChannelScores[i] < hotspotChannelScores[best]) best = i;
  }
  hotspotAutoChannel = HOTSPOT_AUTO_CHANNELS[best];
  return true;
}

static void rememberAutomaticHotspotChannel() {
  if (hotspotLastGoodChannel == hotspotAutoChannel) return;
  Preferences storage;
  // Automatic scans never reclaim profiles. The existing settings word, if
  // present, already has room for the last surveyed channel in its high nibble.
  if (!storage.begin(SETTINGS_NAMESPACE, false) ||
      !(storage.isKey(HOTSPOT_CHANNELS_KEY) ? saveHotspotBankChannel(storage, 3, hotspotAutoChannel) :
        writeHotspotByte(storage, HOTSPOT_LAST_CHANNEL_KEY, hotspotAutoChannel)))
    logEvent("warning", "wifi", "Could not save the automatic channel for a future scan failure");
  hotspotLastGoodChannel = hotspotAutoChannel;
}

static bool hotspotDhcpMatches(const IPAddress &dns) {
  esp_netif_t *netif = WiFi.AP.netif();
  esp_netif_dhcp_status_t state;
  if (!netif || !WiFi.AP.started() || WiFi.AP.localIP() != HOTSPOT_IP || WiFi.AP.gatewayIP() != HOTSPOT_IP ||
      WiFi.AP.subnetMask() != HOTSPOT_SUBNET || esp_netif_dhcps_get_status(netif, &state) != ESP_OK || state != ESP_NETIF_DHCP_STARTED) return false;
  if (!uint32_t(dns)) return true;
  uint8_t offer = 0; // ESP-NETIF GET converts its internal OFFER_DNS mask to a boolean byte.
  return WiFi.AP.dnsIP() == dns && esp_netif_dhcps_option(netif, ESP_NETIF_OP_GET, ESP_NETIF_DOMAIN_NAME_SERVER,
      &offer, sizeof(offer)) == ESP_OK && offer != 0;
}

static HotspotSetupResult prepareWifiHotspot(const HotspotProfile &profile, bool applying,
    uint32_t now, bool driverStarted, uint32_t stopCount);
static HotspotSetupResult prepareWifiHotspot(const HotspotProfile &profile, bool applying,
    uint32_t now, bool driverStarted, uint32_t stopCount) {
  const uint8_t channel = profile.channel ? profile.channel : hotspotAutoChannel;
  if (hotspotSetupPhase == HotspotSetupPhase::Idle || hotspotSetupForPendingProfile != applying) {
    hotspotSetupPhase = HotspotSetupPhase::Starting;
    hotspotSetupForPendingProfile = applying;
    hotspotDhcpApplied = hotspotDhcpAppliedWithDns = false;
    hotspotSetupStage = "radio start";
    nextHotspotDhcpAttemptMs = 0;
    hotspotStartDeadlineMs = now + HOTSPOT_START_TIMEOUT_MS;
    if (!driverStarted) return WiFi.enableAP(true) ? HotspotSetupResult::Waiting : HotspotSetupResult::Failed;
  }
  const bool timedOut = static_cast<int32_t>(now - hotspotStartDeadlineMs) >= 0;
  const HotspotSetupResult waitResult = timedOut ? HotspotSetupResult::Failed : HotspotSetupResult::Waiting;
  if (hotspotSetupPhase == HotspotSetupPhase::Starting) {
    if (!driverStarted) return waitResult;
    if (hotspotForwarding) {
      hotspotForwarding = false;
      if (!WiFi.AP.enableNAPT(false)) logEvent("warning", "wifi", "Hotspot forwarding cleanup failed during setup");
    }
    hotspotOnline = false;
    wifi_bandwidth_t bandwidth;
    if ((esp_wifi_get_bandwidth(WIFI_IF_AP, &bandwidth) != ESP_OK || bandwidth != WIFI_BW_HT20) &&
        !WiFi.AP.bandwidth(WIFI_BW_HT20)) {
      logEvent("warning", "wifi", "Unable to set 20 MHz hotspot bandwidth");
    }
    hotspotSetupStage = "hotspot credentials";
    if (!WiFi.AP.create(profile.ssid, profile.password, channel)) return HotspotSetupResult::Failed;
    hotspotSetupStage = "radio settling";
    hotspotSetupPhase = HotspotSetupPhase::Settling;
    hotspotSetupStopCount = stopCount;
    hotspotSettleSinceMs = millis();
    hotspotStartDeadlineMs = hotspotSettleSinceMs + HOTSPOT_START_TIMEOUT_MS;
    return HotspotSetupResult::Waiting;
  }

  // Radio settings can post a delayed AP stop/start. Leave DHCP untouched until the radio settles.
  if (!driverStarted || hotspotSetupStopCount != stopCount) {
    hotspotSetupStopCount = stopCount;
    hotspotSettleSinceMs = now;
    hotspotDhcpApplied = hotspotDhcpAppliedWithDns = false;
  }
  if (!driverStarted || now - hotspotSettleSinceMs < HOTSPOT_BEACON_PERIOD_MS) return waitResult;
  hotspotSetupStage = "hotspot channel";
  uint8_t operatingChannel = 0;
  wifi_second_chan_t secondary;
  if (esp_wifi_get_channel(&operatingChannel, &secondary) != ESP_OK || operatingChannel != channel) return waitResult;
  const IPAddress wiredDns = ethernetOnline ? ETH.dnsIP() : IPAddress();
  const IPAddress dns = wiredDns.type() == IPv4 && usableEthernetAddress(wiredDns) ? wiredDns : savedEthernetProfile.dns;
  if (nextHotspotDhcpAttemptMs && static_cast<int32_t>(now - nextHotspotDhcpAttemptMs) < 0) return waitResult;
  hotspotSetupStage = "hotspot DHCP";
  if (!hotspotDhcpApplied && (stopCount != hotspotConfiguredAtStopCount || !hotspotDhcpMatches(dns))) {
    // A retained STARTED flag does not prove this AP lifecycle can answer DHCP.
    if (!WiFi.AP.config(HOTSPOT_IP, HOTSPOT_IP, HOTSPOT_SUBNET, IPAddress(), dns)) {
      nextHotspotDhcpAttemptMs = now + 250;
      return waitResult;
    }
    hotspotDhcpApplied = true;
    hotspotDhcpAppliedWithDns = uint32_t(dns) != 0;
  }
  if (!hotspotDhcpMatches(dns)) {
    hotspotSetupStage = "hotspot DHCP readback";
    if (!timedOut || !hotspotDhcpMatches(IPAddress())) {
      nextHotspotDhcpAttemptMs = now + 250;
      return waitResult;
    }
    // Local addresses work. Retry the upstream DNS separately without dropping clients.
    hotspotDns = IPAddress();
  } else {
    hotspotDns = dns;
  }
  hotspotConfiguredAtStopCount = stopCount;
  return HotspotSetupResult::Ready;
}

static void serviceWifiHotspot(uint32_t now) {
  const bool applying = hotspotApplyMs && static_cast<int32_t>(now - hotspotApplyMs) >= 0;
  if (!applying && (!savedHotspot.enabled || (nextHotspotRetryMs && static_cast<int32_t>(now - nextHotspotRetryMs) < 0))) return;
  const HotspotProfile &profile = applying ? pendingHotspot : savedHotspot;
  const bool subnetAvailable = !profile.enabled || wifiHotspotSubnetAvailable();
  if (profile.enabled && subnetAvailable && !profile.channel && !prepareAutomaticHotspotChannel(now)) return;
  const bool stationEnabled = (WiFi.getMode() & WIFI_MODE_STA) != 0;
  const bool driverStarted = WiFi.AP.started();
  const uint32_t stopCount = readHotspotRadioEvents().stops;
  if (hotspotOnline && (!driverStarted || stopCount != hotspotConfiguredAtStopCount)) {
    hotspotOnline = hotspotForwarding = false;
    hotspotDns = IPAddress();
    logEvent("warning", "wifi", "Hotspot radio stopped. Reapplying saved hotspot settings.");
  }
  if (!applying && hotspotOnline && subnetAvailable && !stationEnabled) return;
  bool stationStopped = !stationEnabled;
  if (profile.enabled && subnetAvailable && stationEnabled) {
    hotspotSetupStage = "station to hotspot";
    stationStopped = WiFi.mode(WIFI_MODE_AP);
    if (stationStopped) {
      stationModeNeedsConnection = false;
      wifiOnline = false;
      nextWifiRetryMs = 0;
    }
  }
  bool ready = false;
  if (!profile.enabled) {
    hotspotSetupStage = "hotspot to station";
    if (hotspotForwarding && WiFi.AP.started()) WiFi.AP.enableNAPT(false);
    ready = WiFi.getMode() == WIFI_MODE_STA || WiFi.mode(WIFI_MODE_STA);
    if (ready) {
      hotspotOnline = hotspotForwarding = false;
      hotspotDns = IPAddress();
      stationModeNeedsConnection = !stationEnabled;
    }
  } else if (subnetAvailable && stationStopped) {
    const HotspotSetupResult setup = prepareWifiHotspot(profile, applying, now, driverStarted, stopCount);
    if (setup == HotspotSetupResult::Waiting) return;
    ready = setup == HotspotSetupResult::Ready;
  }
  if (applying && ready) {
    hotspotSetupStage = "saving hotspot settings";
    const bool radioOnly = savedHotspot.enabled == profile.enabled && sameHotspotCredentials(savedHotspot, profile);
    ready = radioOnly ? persistHotspotChannelOnly(profile) : persistHotspotProfile(profile);
  }
  hotspotSetupPhase = HotspotSetupPhase::Idle;
  if (ready) {
    hotspotSetupStage = nullptr;
    hotspotOnline = profile.enabled;
    if (profile.enabled && !profile.channel) rememberAutomaticHotspotChannel();
    if (applying) {
      savedHotspot = profile;
      hotspotProfileChange = "saved";
    }
    logEvent("info", "wifi", savedHotspot.enabled ? "Wi-Fi hotspot ready" : "Wi-Fi hotspot turned off");
  } else {
    hotspotLastSetupFailure = subnetAvailable ? hotspotSetupStage : "address overlap";
    hotspotSetupStage = nullptr;
    stopWifiHotspot();
    nextHotspotRetryMs = now + 5000UL;
    const char *reason = subnetAvailable ? "unavailable" : "address-conflict";
    if (strcmp(hotspotProfileChange, reason)) logEvent("warning", "wifi", subnetAvailable ? "Wi-Fi hotspot setup failed" : "Wi-Fi hotspot subnet overlaps another network");
    hotspotProfileChange = reason;
  }
  if (applying) hotspotApplyMs = 0;
}

static void selectPreferredNetworkInterface() { // Select the normal measured Ethernet or Wi-Fi route.
  const uint32_t gateway = ethernetOnline ? uint32_t(ETH.gatewayIP()) : 0U; // Sample the route once after the station owner has run.
  const bool wiredGateway = gateway && !ethernetConfigurationChangePending() && (ethernetGatewayReachable || savedHotspot.enabled); // Preserve hotspot routing while requiring a proven gateway for station cutover.
  if (wiredGateway || (ethernetOnline && !gateway && !wifiOnline)) { // Keep direct equipment Ethernet reachable without inventing an upstream gateway.
    if (!ETH.isDefault()) Network.setDefaultInterface(ETH); // Select Ethernet only when it is not already selected.
  } else if (wifiOnline && !WiFi.STA.isDefault()) { // Fall back to a live station when wired access is unavailable.
    Network.setDefaultInterface(WiFi.STA); // Select the active station without starting a tunnel.
  }
}

static void closeEthernetGatewayProbe() { // Close the one bounded gateway probe without disturbing either network interface.
  if (ethernetGatewayProbeSocket >= 0) close(ethernetGatewayProbeSocket); // Release only the probe socket owned by this state machine.
  ethernetGatewayProbeSocket = -1; // Publish that no probe is currently awaiting a result.
  ethernetGatewayProbeStartedMs = 0; // Clear the elapsed-time anchor for the completed attempt.
}

static bool ethernetGatewayProbeAllowed(uint32_t gateway) { // Reuse the same transaction gates for fresh probes and steady wired operation.
  return ethernetOnline && gateway && !savedHotspot.enabled && !wifiProfileTrial && // Never take over a hotspot or station trial.
      !wifiConfigurationApplyMs && !ethernetConfigurationChangePending() && !hotspotConfigurationChangePending() &&
      !otaDiagnostics.updateActive; // Do not change radio ownership during a role, profile, or firmware transaction.
}

static void resumeStationAfterWiredLoss() { // Return radio ownership to the saved profile when wired proof is lost.
  if (!ethernetStationIdle) return; // Leave backoff intact for a station that is already trying to reconnect.
  ethernetStationIdle = false; // Release the station service for this same control pass.
  stationModeNeedsConnection = true; // Use the ordinary station startup path and existing credentials.
  nextWifiRetryMs = 0; // Ignore the retry timer from the intentional station shutdown at wired cutover.
}

static void recordEthernetGatewayProbe(bool reachable, uint32_t now) { // Apply one fresh result with bounded transition hysteresis.
  closeEthernetGatewayProbe(); // Ensure the next result starts with a clean socket state.
  ethernetGatewayReachable = reachable; // Publish the fresh result separately from the saved gateway address.
  nextEthernetGatewayProbeMs = now + (reachable && ethernetStationIdle ? ETHERNET_GATEWAY_PROBE_STABLE_INTERVAL_MS : ETHERNET_GATEWAY_PROBE_INTERVAL_MS); // Defer stable probes while retaining fast fallback checks.
  if (reachable) { // Count fresh successful gateway observations.
    ethernetGatewayFailures = 0; // A success breaks the consecutive failure run.
    if (ethernetGatewaySuccesses < ETHERNET_GATEWAY_HYSTERESIS) ++ethernetGatewaySuccesses; // Saturate success hysteresis.
  } else { // Count fresh failed gateway observations.
    ethernetGatewaySuccesses = 0; // A failure breaks the consecutive success run.
    if (ethernetGatewayFailures < ETHERNET_GATEWAY_HYSTERESIS) ++ethernetGatewayFailures; // Saturate failure hysteresis.
  }
  if (!ethernetStationIdle && ethernetGatewaySuccesses >= ETHERNET_GATEWAY_HYSTERESIS) { // Idle Wi-Fi only after fresh wired proof.
    ethernetStationIdle = true; // Make the station service leave the radio stopped on its next pass.
    wifiOnline = false; // Do not retain an old station lease as live route evidence.
    stationModeNeedsConnection = false; // Prevent the current station pass from immediately reconnecting.
    if (WiFi.getMode() & WIFI_MODE_STA) { // A normal wired boot never opened a station to tear down.
      WiFi.disconnect(false, false); // Release an actual emergency connection while retaining its saved profile.
      WiFi.mode(WIFI_MODE_NULL); // Hand the full radio back to Bluetooth after verified Ethernet recovery.
    } // Do not call station operations when Wi-Fi was never initialized.
    logEvent("info", "ethernet", "Wired gateway confirmed; Wi-Fi station idled"); // Record the observable route ownership transition.
  } else if (ethernetStationIdle && ethernetGatewayFailures >= ETHERNET_GATEWAY_HYSTERESIS) { // Restore Wi-Fi after fresh wired loss evidence.
    resumeStationAfterWiredLoss(); // Use the same immediate fallback as a physical link loss.
    logEvent("warning", "ethernet", "Wired gateway unavailable; restoring Wi-Fi station"); // Record the fallback transition without deleting credentials.
  }
}

static void serviceEthernetGatewayProbe(uint32_t now) { // Run one nonblocking TCP reachability check against the configured gateway only.
  if (otaDiagnostics.updateActive) { closeEthernetGatewayProbe(); return; } // Freeze the working radio role throughout an upload.
  const uint32_t currentGateway = ethernetOnline ? uint32_t(ETH.gatewayIP()) : 0U; // Bind validation, hysteresis and connect to a single observed gateway.
  if (currentGateway != ethernetGatewayProbeAddress) { // Treat a changed gateway as a new uplink trial.
    closeEthernetGatewayProbe(); // Cancel any socket aimed at the previous gateway.
    ethernetGatewayProbeAddress = currentGateway; // Bind future proof to this exact gateway address.
    ethernetGatewayReachable = false; // Never carry old reachability across a gateway change.
    ethernetGatewaySuccesses = ethernetGatewayFailures = 0; // Require fresh hysteresis for the new gateway.
    nextEthernetGatewayProbeMs = now;
    resumeStationAfterWiredLoss(); // Restore fallback while the changed gateway proves itself.
  }
  if (!ethernetGatewayProbeAllowed(currentGateway)) { // Leave explicit hotspot mode and active settings or OTA trials untouched.
    closeEthernetGatewayProbe(); // Cancel only an in-flight probe when its eligibility disappears.
    ethernetGatewayReachable = false; // Prevent a stale result from being treated as fresh proof.
    ethernetGatewaySuccesses = ethernetGatewayFailures = 0; // Require new observations after the transaction completes.
    nextEthernetGatewayProbeMs = now + ETHERNET_GATEWAY_PROBE_INTERVAL_MS; // Avoid an immediate retry loop after a transaction or link loss.
    resumeStationAfterWiredLoss(); // Restore fallback while a trial is running or the link is down.
    return; // Leave the rest of the network service nonblocking.
  }
  if (ethernetGatewayProbeSocket >= 0) { // Poll the existing nonblocking connect attempt.
    fd_set writable; FD_ZERO(&writable); FD_SET(ethernetGatewayProbeSocket, &writable); timeval immediate{}; // Ask lwIP whether the descriptor is writable without waiting.
    const int selected = select(ethernetGatewayProbeSocket + 1, nullptr, &writable, nullptr, &immediate); // Keep this service pass zero-wait and bounded.
    if (selected <= 0 || !FD_ISSET(ethernetGatewayProbeSocket, &writable)) { // Keep waiting while the handshake remains in progress.
      if (now - ethernetGatewayProbeStartedMs >= ETHERNET_GATEWAY_PROBE_TIMEOUT_MS) recordEthernetGatewayProbe(false, now); // Expire only after the bounded timeout.
      return; // Do not read SO_ERROR until the socket is writable.
    }
    int socketError = 0; socklen_t errorLength = sizeof(socketError); // Prepare the bounded completion readback.
    if (getsockopt(ethernetGatewayProbeSocket, SOL_SOCKET, SO_ERROR, &socketError, &errorLength) == 0 && (socketError == 0 || socketError == ECONNREFUSED)) { // Accept only a completed TCP handshake.
      recordEthernetGatewayProbe(true, now); // Treat the gateway as freshly reachable on this wired interface.
    } else if (socketError || now - ethernetGatewayProbeStartedMs >= ETHERNET_GATEWAY_PROBE_TIMEOUT_MS) {
      recordEthernetGatewayProbe(false, now); // Treat timeout, refusal, or route failure as one fresh negative result.
    } // Keep waiting when the nonblocking handshake is still in progress.
    return; // Never start a second probe while this one is pending.
  }
  if (static_cast<int32_t>(now - nextEthernetGatewayProbeMs) < 0) return; // Observe the fixed retry interval without sleeping.
  const int socketHandle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP); // Use the configured gateway as the sole probe destination.
  if (socketHandle < 0) { recordEthernetGatewayProbe(false, now); return; } // Record a bounded failure when no socket is available.
  struct ifreq interface{}; // Resolve the live W5500 interface name before selecting the source path.
  const bool interfaceNamed = ETH.netif() && esp_netif_get_netif_impl_name(ETH.netif(), interface.ifr_name) == ESP_OK; // Keep binding portable when the SDK exposes the interface name.
#ifdef SO_BINDTODEVICE
  if (interfaceNamed && setsockopt(socketHandle, SOL_SOCKET, SO_BINDTODEVICE, &interface, sizeof(interface)) != 0) { close(socketHandle); recordEthernetGatewayProbe(false, now); return; } // Force the probe onto Ethernet when lwIP supports device binding.
#else
  (void)interfaceNamed; // Use the source-address fallback on SDKs without SO_BINDTODEVICE.
#endif
  sockaddr_in local{}; local.sin_family = AF_INET; local.sin_addr.s_addr = uint32_t(ETH.localIP()); // Bind the source to the live Ethernet address as the portable fallback.
  if (bind(socketHandle, reinterpret_cast<sockaddr *>(&local), sizeof(local)) != 0) { close(socketHandle); recordEthernetGatewayProbe(false, now); return; } // Reject a probe that cannot be owned by the wired interface.
  const int flags = fcntl(socketHandle, F_GETFL, 0); // Read the current descriptor flags before making connect nonblocking.
  if (flags < 0 || fcntl(socketHandle, F_SETFL, flags | O_NONBLOCK) != 0) { close(socketHandle); recordEthernetGatewayProbe(false, now); return; } // Preserve the service loop's nonblocking guarantee.
  sockaddr_in destination{}; destination.sin_family = AF_INET; destination.sin_port = htons(80); destination.sin_addr.s_addr = currentGateway; // Probe only the validated gateway for this attempt.
  const int result = connect(socketHandle, reinterpret_cast<sockaddr *>(&destination), sizeof(destination)); // Start one bounded gateway handshake.
  if (result == 0) { close(socketHandle); recordEthernetGatewayProbe(true, now); return; } // Accept an immediately completed handshake.
  if (errno == ECONNREFUSED) { close(socketHandle); recordEthernetGatewayProbe(true, now); return; } // A refusal is a reply from the gateway.
  if (errno != EINPROGRESS && errno != EALREADY) { close(socketHandle); recordEthernetGatewayProbe(false, now); return; } // Reject immediate route, address, or interface errors.
  ethernetGatewayProbeSocket = socketHandle; // Publish the pending socket for later zero-wait polling.
  ethernetGatewayProbeStartedMs = now; // Start the bounded timeout window.
}

static void serviceHotspotSharing(uint32_t now) {
  if (nextHotspotUplinkCheckMs && static_cast<int32_t>(now - nextHotspotUplinkCheckMs) < 0) return;
  nextHotspotUplinkCheckMs = now + 1000UL;
  // The SDK uses global DNS slots. A station disconnect can clear a manual Ethernet resolver.
  if (wifiOnline && !savedHotspot.enabled && WifiProfileJournal::ownsRadio() && WiFi.STA.isDefault()) { // Restore a fallback lease only when Wi-Fi owns the current route.
    for (unsigned slot=0;slot<2;++slot) { // Preserve the main and backup IPv4 resolvers independently.
      const IPAddress dns(stationLeaseDns[slot]); // Read the accepted lease on its network owner.
      if (uint32_t(dns) && WiFi.STA.dnsIP(slot)!=dns) WiFi.STA.dnsIP(slot,dns); // Leave an empty DHCP option alone and avoid redundant SDK writes.
    }
  }
  if (hotspotWiredRouteReady() && uint32_t(savedEthernetProfile.ip) && ETH.localIP() == savedEthernetProfile.ip && // Restore the saved Ethernet resolver whenever Ethernet is the selected uplink, including enrolled station profiles.
      usableEthernetAddress(savedEthernetProfile.dns) && ETH.dnsIP() != savedEthernetProfile.dns) {
    ETH.dnsIP(0, savedEthernetProfile.dns);
  }
  if (!wifiHotspotOnline()) return;
  if (!hotspotWiredRouteReady()) {
    if (hotspotForwarding) {
      hotspotForwarding = false;
      if (!WiFi.AP.enableNAPT(false)) logEvent("warning", "wifi", "Hotspot forwarding cleanup failed. Local hotspot remains available.");
    }
    return;
  }
  const IPAddress dns = ETH.dnsIP();
  if (dns.type() != IPv4 || !usableEthernetAddress(dns)) return;
  if (dns != hotspotDns) {
    // A configured DHCP DNS option can change without restarting the DHCP server.
    const bool configured = uint32_t(hotspotDns) || hotspotDhcpAppliedWithDns ? WiFi.AP.dnsIP(0, dns) :
        WiFi.AP.config(HOTSPOT_IP, HOTSPOT_IP, HOTSPOT_SUBNET, IPAddress(), dns);
    if (!configured) return;
    hotspotDhcpAppliedWithDns = true;
    if (!hotspotDhcpMatches(dns)) return;
    hotspotDns = dns;
  }
  if (!hotspotForwarding) hotspotForwarding = WiFi.AP.enableNAPT(true);
}

bool configureEthernetAddress(const String &address) {
  // Preserve the commissioned direct-network diagnostic command.
  EthernetProfile requested;
  if (!ethernetStarted || ethernetConfigurationChangePending() || wifiConfigurationChangePending() ||
      otaDiagnostics.updateActive || !parseEthernetProfile(String("manual,") + address + ",255.255.255.0,0.0.0.0,0.0.0.0", requested) ||
      requested.ip[0] != 192 || requested.ip[1] != 168) return false;
  if (settingsHasUnifiedGeneration()) { String error; const bool started = stageEthernetConfiguration(encodeEthernetProfile(requested), error); Serial.println(started ? "Ethernet change is pending" : error.c_str()); return started; } // Route the serial diagnostic through the same trial and card settings save.
  if (!applyEthernetProfile(requested) || !persistEthernetProfile(requested)) {
    restoreEthernetProfile();
    return false;
  }
  savedEthernetProfile = requested;
  ethernetProfileChange = "saved";
  selectPreferredNetworkInterface();
  logEvent("info", "ethernet", String("Saved direct-network address ") + address + "/24; no gateway");
  return true;
}

void beginHotspotPreferences() {
  HotspotRadioPreferences stored{};
  if (readOnboardRadioRecord(reinterpret_cast<uint8_t *>(&stored), sizeof(stored)) && stored.version == 1 &&
      (stored.lastAutomatic == 0 || stored.lastAutomatic == 1 || stored.lastAutomatic == 6 || stored.lastAutomatic == 11)) {
    bool valid = true;
    for (uint8_t channel : stored.bank) if (channel != 255 && !validHotspotChannel(channel)) valid = false;
    if (valid) hotspotRadioPreferences = stored;
  }
  Preferences storage;
  if (storage.begin(SETTINGS_NAMESPACE, true)) {
    uint8_t selection;
    if (!settingsStartupRecoveryHold && !settingsHasUnifiedGeneration() && !readCommittedHotspot(storage, selection, savedHotspot)) hotspotLastSetupFailure = "saved hotspot credentials"; // Only a normal pre-migration startup may read the legacy hotspot profile.
    const uint8_t packedLast = savedChannelNibble(storage, 3);
    const uint8_t lastChannel = packedLast <= 11 ? packedLast : storage.getUChar(HOTSPOT_LAST_CHANNEL_KEY,
        hotspotRadioPreferences.lastAutomatic ? hotspotRadioPreferences.lastAutomatic : 1);
    if (lastChannel == 6 || lastChannel == 11) hotspotLastGoodChannel = lastChannel;
    storage.end();
  }
  if (!settingsStartupRecoveryHold && !settingsHasUnifiedGeneration()) beginHotspotModeTrial(); // Never replay a legacy trial while the controller is in recovery.
  // A reset during the scan or before the file commits returns to the saved channel.
  const bool tryAuto = !settingsStartupRecoveryHold && !settingsHasUnifiedGeneration() && retainedAutoChannelRequest == HOTSPOT_AUTO_REQUEST && esp_reset_reason() == ESP_RST_SW; // Keep the saved channel during recovery.
  retainedAutoChannelRequest = 0;
  if (tryAuto && !hotspotBootTrial && savedHotspot.enabled && savedHotspot.channel) {
    pendingHotspot = savedHotspot;
    pendingHotspot.channel = 0;
    hotspotProfileChange = "checking";
    hotspotApplyMs = millis() ? millis() : 1;
  }
}
