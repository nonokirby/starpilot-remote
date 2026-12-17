#pragma once

#include <cstdint>
#include <string>

#include "config_store.h"

namespace starpilot {

class WifiManager {
 public:
  // Apply configured networks and immediately attempt connection.
  void begin(const DeviceConfig& config);

  // Non-blocking periodic maintenance (auto-reconnect with exponential backoff).
  void loop();

  // Force an immediate reconnect attempt (e.g. after config reload).
  bool reconnectNow(uint32_t timeoutMs = 15000);

  bool isConnected() const;
  std::string currentSsid() const;
  std::string localIpString() const;
  uint32_t localIpHostOrder() const;
  uint32_t subnetMaskHostOrder() const;
  uint32_t gatewayIpHostOrder() const;
  int32_t rssi() const;

  // Increments every time Wi-Fi transitions to a new connection/IP.
  // Consumers use this to know when to re-run StarPilot discovery.
  uint32_t connectionGeneration() const { return generation_; }

 private:
  bool connectBestNetwork(uint32_t perNetworkTimeoutMs);
  bool connectSingle(const WifiCredential& cred, uint32_t timeoutMs);
  void recordConnectedState();

  std::vector<WifiCredential> networks_;
  bool wasConnected_ = false;
  uint32_t generation_ = 0;
  uint32_t lastIp_ = 0;
  std::string lastSsid_;

  uint32_t nextReconnectMs_ = 0;
  uint32_t backoffMs_ = 2000;
};

}  // namespace starpilot
