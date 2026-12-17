#pragma once

#include <cstdint>
#include <string>

#include "config_store.h"
#include "galaxy_protocol.h"
#include "wifi_manager.h"

namespace starpilot {

struct GalaxyTarget {
  bool valid = false;
  bool useHttps = false;
  std::string ip;            // Literal IPv4 on LAN, or hostname for HTTPS reverse proxy
  uint16_t port = 8082;
  std::string hostHeader;    // Exact Host header (mirrors HTTPClient behavior)
  std::string originHeader;  // Exact Origin header required for POST/DELETE
  std::string discoveredVia; // Strategy that found this target
  SessionInfo probeSession;  // Session info returned during verification probe
  SessionCookie probeCookie; // Optional Set-Cookie received during verification probe
};

class GalaxyDiscovery {
 public:
  // Runs multi-stage discovery to find and verify the StarPilot Galaxy server on the
  // current network:
  //   1. Reverse proxy HTTPS URL override (if configured)
  //   2. Explicit host/IP override (if configured)
  //   3. Per-SSID NVS cached IP (unless bypassCache == true)
  //   4. DNS-SD / Bonjour browse for _sp-galaxy._tcp.local. (lan_discovery.py)
  //   5. mDNS hostnames galaxy.local .. galaxy-9.local (mdns.py)
  //   6. Gateway & StarPilot hotspot IP (172.31.254.1)
  //   7. Fast batched non-blocking /24 TCP subnet scan on port 8082 (fallback)
  bool discover(const DeviceConfig& config,
                const WifiManager& wifi,
                GalaxyTarget& outTarget,
                bool bypassCache = false);

  // Verifies that ip:port serves StarPilot Galaxy's /api/auth/session JSON endpoint.
  bool probeGalaxyHttp(const std::string& ip,
                       uint16_t port,
                       uint16_t timeoutMs,
                       SessionInfo& outSession,
                       SessionCookie& outCookie);

  // Clear all NVS cached StarPilot IPs.
  void clearCache();

 private:
  bool ensureMdnsStarted(uint32_t wifiGeneration);
  bool tryCachedIp(const std::string& ssid,
                   uint16_t port,
                   uint16_t timeoutMs,
                   GalaxyTarget& outTarget);
  bool tryMdnsService(uint16_t fallbackPort,
                      uint16_t timeoutMs,
                      GalaxyTarget& outTarget);
  bool tryMdnsHostnames(uint16_t port,
                        uint16_t timeoutMs,
                        GalaxyTarget& outTarget);
  bool tryGatewayAndHotspot(const WifiManager& wifi,
                            uint16_t port,
                            uint16_t timeoutMs,
                            GalaxyTarget& outTarget);
  bool trySubnetScan(const WifiManager& wifi,
                     uint16_t port,
                     uint16_t timeoutMs,
                     GalaxyTarget& outTarget);

  void saveCachedIp(const std::string& ssid, const std::string& ip, uint16_t port);
  bool loadCachedIp(const std::string& ssid, std::string& outIp, uint16_t& outPort);
  static std::string ssidCacheKey(const std::string& ssid);

  bool mdnsReady_ = false;
  uint32_t mdnsWifiGen_ = 0;
};

}  // namespace starpilot
