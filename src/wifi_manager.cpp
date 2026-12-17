#include "wifi_manager.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>

#include <algorithm>

#include "galaxy_protocol.h"

namespace starpilot {

namespace {

uint32_t ipAddressToHostOrder(const IPAddress& ip) {
  return (static_cast<uint32_t>(ip[0]) << 24) |
         (static_cast<uint32_t>(ip[1]) << 16) |
         (static_cast<uint32_t>(ip[2]) << 8) |
         static_cast<uint32_t>(ip[3]);
}

constexpr uint32_t kMinBackoffMs = 2000;
constexpr uint32_t kMaxBackoffMs = 30000;

}  // namespace

void WifiManager::begin(const DeviceConfig& config) {
  networks_ = config.wifiNetworks;
  wasConnected_ = false;
  backoffMs_ = kMinBackoffMs;
  nextReconnectMs_ = 0;

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);  // We manage multi-SSID failover and backoff explicitly.
  WiFi.setHostname("starpilot-remote");
  // Disable Wi-Fi modem sleep so mDNS multicast and LAN probes are never dropped.
  esp_wifi_set_ps(WIFI_PS_NONE);

  if (networks_.empty()) {
    Serial.println("[wifi] No Wi-Fi networks configured.");
    return;
  }

  reconnectNow(12000);
}

void WifiManager::loop() {
  const bool connected = (WiFi.status() == WL_CONNECTED);

  if (connected) {
    const uint32_t curIp = ipAddressToHostOrder(WiFi.localIP());
    const std::string curSsid = WiFi.SSID().c_str();
    if (!wasConnected_ || curIp != lastIp_ || curSsid != lastSsid_) {
      recordConnectedState();
    }
    wasConnected_ = true;
    backoffMs_ = kMinBackoffMs;
    return;
  }

  if (wasConnected_) {
    Serial.println("[wifi] Connection lost.");
    wasConnected_ = false;
    nextReconnectMs_ = millis() + backoffMs_;
  }

  if (networks_.empty()) {
    return;
  }

  const uint32_t now = millis();
  if (static_cast<int32_t>(now - nextReconnectMs_) >= 0) {
    Serial.printf("[wifi] Reconnecting (backoff=%ums)...\n", static_cast<unsigned>(backoffMs_));
    if (!connectBestNetwork(10000)) {
      backoffMs_ = std::min(backoffMs_ * 2, kMaxBackoffMs);
      nextReconnectMs_ = millis() + backoffMs_;
    }
  }
}

bool WifiManager::reconnectNow(uint32_t timeoutMs) {
  if (networks_.empty()) {
    return false;
  }
  backoffMs_ = kMinBackoffMs;
  const bool ok = connectBestNetwork(timeoutMs);
  if (!ok) {
    nextReconnectMs_ = millis() + backoffMs_;
  }
  return ok;
}

bool WifiManager::connectBestNetwork(uint32_t perNetworkTimeoutMs) {
  if (networks_.size() == 1) {
    return connectSingle(networks_[0], perNetworkTimeoutMs);
  }

  // Multiple networks configured (e.g., home Wi-Fi + TheGalaxy-XXXX hotspot):
  // scan and try visible configured SSIDs ordered by strongest signal first.
  Serial.println("[wifi] Scanning for configured networks...");
  const int found = WiFi.scanNetworks(/*async=*/false, /*show_hidden=*/false);

  struct RankedNetwork {
    size_t index;
    int32_t rssi;
  };
  std::vector<RankedNetwork> visible;

  if (found > 0) {
    for (int i = 0; i < found; ++i) {
      const std::string scannedSsid = WiFi.SSID(i).c_str();
      const int32_t scannedRssi = WiFi.RSSI(i);
      for (size_t idx = 0; idx < networks_.size(); ++idx) {
        if (networks_[idx].ssid == scannedSsid) {
          auto it = std::find_if(visible.begin(), visible.end(),
                                 [idx](const RankedNetwork& r) { return r.index == idx; });
          if (it == visible.end()) {
            visible.push_back(RankedNetwork{idx, scannedRssi});
          } else if (scannedRssi > it->rssi) {
            it->rssi = scannedRssi;
          }
        }
      }
    }
  }
  WiFi.scanDelete();

  std::sort(visible.begin(), visible.end(),
            [](const RankedNetwork& a, const RankedNetwork& b) { return a.rssi > b.rssi; });

  for (const auto& entry : visible) {
    Serial.printf("[wifi] Visible match: '%s' (%d dBm)\n",
                  networks_[entry.index].ssid.c_str(), static_cast<int>(entry.rssi));
    if (connectSingle(networks_[entry.index], perNetworkTimeoutMs)) {
      return true;
    }
  }

  // Fallback for hidden SSIDs that did not appear in the scan results.
  for (size_t idx = 0; idx < networks_.size(); ++idx) {
    const bool alreadyTried = std::any_of(visible.begin(), visible.end(),
                                          [idx](const RankedNetwork& r) { return r.index == idx; });
    if (!alreadyTried && connectSingle(networks_[idx], perNetworkTimeoutMs)) {
      return true;
    }
  }

  return false;
}

bool WifiManager::connectSingle(const WifiCredential& cred, uint32_t timeoutMs) {
  Serial.printf("[wifi] Connecting to '%s'...\n", cred.ssid.c_str());
  WiFi.disconnect(false, false);
  delay(50);

  if (cred.password.empty()) {
    WiFi.begin(cred.ssid.c_str());
  } else {
    WiFi.begin(cred.ssid.c_str(), cred.password.c_str());
  }

  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < timeoutMs) {
    wl_status_t st = WiFi.status();
    if (st == WL_NO_SSID_AVAIL || st == WL_CONNECT_FAILED) {
      Serial.printf("[wifi] Connect failed early (status=%d)\n", static_cast<int>(st));
      break;
    }
    delay(150);
  }

  if (WiFi.status() == WL_CONNECTED) {
    recordConnectedState();
    wasConnected_ = true;
    backoffMs_ = kMinBackoffMs;
    return true;
  }

  Serial.printf("[wifi] Timed out connecting to '%s' (status=%d)\n",
                cred.ssid.c_str(), static_cast<int>(WiFi.status()));
  WiFi.disconnect(false, false);
  return false;
}

void WifiManager::recordConnectedState() {
  lastIp_ = ipAddressToHostOrder(WiFi.localIP());
  lastSsid_ = WiFi.SSID().c_str();
  ++generation_;
  Serial.printf("[wifi] Connected! SSID='%s' IP=%s Mask=%s GW=%s RSSI=%d dBm (gen=%u)\n",
                lastSsid_.c_str(),
                localIpString().c_str(),
                ipv4ToString(subnetMaskHostOrder()).c_str(),
                ipv4ToString(gatewayIpHostOrder()).c_str(),
                static_cast<int>(WiFi.RSSI()),
                static_cast<unsigned>(generation_));
}

bool WifiManager::isConnected() const {
  return WiFi.status() == WL_CONNECTED;
}

std::string WifiManager::currentSsid() const {
  return isConnected() ? std::string(WiFi.SSID().c_str()) : std::string();
}

std::string WifiManager::localIpString() const {
  return isConnected() ? ipv4ToString(localIpHostOrder()) : std::string("0.0.0.0");
}

uint32_t WifiManager::localIpHostOrder() const {
  return isConnected() ? ipAddressToHostOrder(WiFi.localIP()) : 0u;
}

uint32_t WifiManager::subnetMaskHostOrder() const {
  return isConnected() ? ipAddressToHostOrder(WiFi.subnetMask()) : 0u;
}

uint32_t WifiManager::gatewayIpHostOrder() const {
  return isConnected() ? ipAddressToHostOrder(WiFi.gatewayIP()) : 0u;
}

int32_t WifiManager::rssi() const {
  return isConnected() ? WiFi.RSSI() : 0;
}

}  // namespace starpilot
