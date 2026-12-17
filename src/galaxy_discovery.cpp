#include "galaxy_discovery.h"

#include <Arduino.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <fcntl.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

namespace starpilot {

namespace {

constexpr const char* kPrefsNamespace = "sp_disc";
constexpr size_t kParallelScanBatch = 16;

uint32_t ipAddressToHostOrder(const IPAddress& ip) {
  return (static_cast<uint32_t>(ip[0]) << 24) |
         (static_cast<uint32_t>(ip[1]) << 16) |
         (static_cast<uint32_t>(ip[2]) << 8) |
         static_cast<uint32_t>(ip[3]);
}

GalaxyTarget makeLanTarget(const std::string& ip,
                           uint16_t port,
                           const std::string& via,
                           const SessionInfo& session,
                           const SessionCookie& cookie) {
  GalaxyTarget target;
  target.valid = true;
  target.useHttps = false;
  target.ip = ip;
  target.port = port;
  target.hostHeader = buildHostHeader(ip, port, false);
  target.originHeader = buildOriginHeader(target.hostHeader, false);
  target.discoveredVia = via;
  target.probeSession = session;
  target.probeCookie = cookie;
  return target;
}

// Probe a batch of up to kParallelScanBatch IPs simultaneously with non-blocking TCP sockets
// to find which ones accept a TCP connection on `port`.
std::vector<uint32_t> tcpScanBatch(const std::vector<uint32_t>& batch,
                                   uint16_t port,
                                   uint16_t timeoutMs) {
  struct Pending {
    int fd;
    uint32_t ip;
  };

  std::vector<Pending> pending;
  pending.reserve(batch.size());
  std::vector<uint32_t> openIps;

  for (uint32_t ip : batch) {
    int fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
      continue;
    }

    int flags = lwip_fcntl(fd, F_GETFL, 0);
    lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(ip);

    int rc = lwip_connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc == 0) {
      openIps.push_back(ip);
      lwip_close(fd);
    } else if (errno == EINPROGRESS) {
      pending.push_back(Pending{fd, ip});
    } else {
      lwip_close(fd);
    }
  }

  const uint32_t deadline = millis() + timeoutMs;
  while (!pending.empty()) {
    const int32_t remaining = static_cast<int32_t>(deadline - millis());
    if (remaining <= 0) {
      break;
    }

    fd_set writeSet;
    FD_ZERO(&writeSet);
    int maxFd = -1;
    for (const auto& item : pending) {
      FD_SET(item.fd, &writeSet);
      if (item.fd > maxFd) {
        maxFd = item.fd;
      }
    }

    timeval tv{};
    tv.tv_sec = remaining / 1000;
    tv.tv_usec = (remaining % 1000) * 1000;

    int ready = lwip_select(maxFd + 1, nullptr, &writeSet, nullptr, &tv);
    if (ready <= 0) {
      break;
    }

    for (auto it = pending.begin(); it != pending.end();) {
      if (FD_ISSET(it->fd, &writeSet)) {
        int soError = 0;
        socklen_t errLen = sizeof(soError);
        if (lwip_getsockopt(it->fd, SOL_SOCKET, SO_ERROR, &soError, &errLen) == 0 &&
            soError == 0) {
          openIps.push_back(it->ip);
        }
        lwip_close(it->fd);
        it = pending.erase(it);
      } else {
        ++it;
      }
    }
  }

  for (const auto& item : pending) {
    lwip_close(item.fd);
  }
  return openIps;
}

}  // namespace

bool GalaxyDiscovery::discover(const DeviceConfig& config,
                               const WifiManager& wifi,
                               GalaxyTarget& outTarget,
                               bool bypassCache) {
  outTarget = GalaxyTarget{};
  if (!wifi.isConnected()) {
    Serial.println("[disc] Wi-Fi not connected; skipping discovery.");
    return false;
  }

  // Stage 1: Explicit HTTPS reverse proxy mode.
  if (!config.galaxy.reverseProxyUrl.empty()) {
    ParsedProxyOrigin parsed = parseReverseProxyOrigin(config.galaxy.reverseProxyUrl);
    if (!parsed.valid) {
      Serial.printf("[disc] Invalid galaxy.reverse_proxy_url: '%s'\n",
                    config.galaxy.reverseProxyUrl.c_str());
      return false;
    }
    outTarget.valid = true;
    outTarget.useHttps = true;
    outTarget.ip = parsed.host;
    outTarget.port = parsed.port;
    outTarget.hostHeader = parsed.hostHeader;
    outTarget.originHeader = parsed.origin;
    outTarget.discoveredVia = "reverse_proxy";
    Serial.printf("[disc] Using configured reverse proxy: %s\n", outTarget.originHeader.c_str());
    return true;
  }

  const uint16_t port = config.galaxy.port;
  const uint16_t timeoutMs = config.discovery.probeTimeoutMs;
  const std::string ssid = wifi.currentSsid();

  // Stage 2: Explicit host/IP override from /config.json.
  if (!config.galaxy.host.empty()) {
    std::string resolvedIp = config.galaxy.host;
    uint32_t parsedIp = 0;
    if (!parseIpv4(resolvedIp, parsedIp)) {
      IPAddress dnsIp;
      if (WiFi.hostByName(config.galaxy.host.c_str(), dnsIp)) {
        resolvedIp = ipv4ToString(ipAddressToHostOrder(dnsIp));
      } else if (config.discovery.enableMdns && ensureMdnsStarted(wifi.connectionGeneration())) {
        std::string shortName = config.galaxy.host;
        const std::string suffix = ".local";
        if (shortName.size() > suffix.size() &&
            shortName.compare(shortName.size() - suffix.size(), suffix.size(), suffix) == 0) {
          shortName.resize(shortName.size() - suffix.size());
        }
        IPAddress mdnsIp = MDNS.queryHost(shortName.c_str(), 1500);
        const uint32_t mdnsHostOrder = ipAddressToHostOrder(mdnsIp);
        if (mdnsHostOrder != 0) {
          resolvedIp = ipv4ToString(mdnsHostOrder);
        }
      }
    }

    SessionInfo session;
    SessionCookie cookie;
    Serial.printf("[disc] Probing configured host override %s:%u...\n", resolvedIp.c_str(), port);
    if (probeGalaxyHttp(resolvedIp, port, std::max<uint16_t>(timeoutMs, 1000), session, cookie)) {
      outTarget = makeLanTarget(resolvedIp, port, "config_override", session, cookie);
      saveCachedIp(ssid, resolvedIp, port);
      return true;
    }
    Serial.println("[disc] Configured host override did not respond as StarPilot Galaxy.");
    return false;
  }

  // Stage 3: Per-SSID NVS cached last-known IP (instant reconnect on same network).
  if (!bypassCache && tryCachedIp(ssid, port, std::max<uint16_t>(timeoutMs, 800), outTarget)) {
    return true;
  }

  // Stage 4 & 5: mDNS / Bonjour discovery.
  if (config.discovery.enableMdns && ensureMdnsStarted(wifi.connectionGeneration())) {
    if (tryMdnsService(port, std::max<uint16_t>(timeoutMs, 800), outTarget)) {
      saveCachedIp(ssid, outTarget.ip, outTarget.port);
      return true;
    }
    if (tryMdnsHostnames(port, std::max<uint16_t>(timeoutMs, 800), outTarget)) {
      saveCachedIp(ssid, outTarget.ip, outTarget.port);
      return true;
    }
  }

  // Stage 6: Gateway & StarPilot hotspot IP (172.31.254.1).
  if (tryGatewayAndHotspot(wifi, port, std::max<uint16_t>(timeoutMs, 800), outTarget)) {
    saveCachedIp(ssid, outTarget.ip, outTarget.port);
    return true;
  }

  // Stage 7: Fast batched non-blocking /24 subnet scan fallback.
  if (config.discovery.enableSubnetScan) {
    if (trySubnetScan(wifi, port, timeoutMs, outTarget)) {
      saveCachedIp(ssid, outTarget.ip, outTarget.port);
      return true;
    }
  }

  Serial.println("[disc] StarPilot Galaxy device not found on this network.");
  return false;
}

bool GalaxyDiscovery::probeGalaxyHttp(const std::string& ip,
                                      uint16_t port,
                                      uint16_t timeoutMs,
                                      SessionInfo& outSession,
                                      SessionCookie& outCookie) {
  outSession = SessionInfo{};
  outCookie = SessionCookie{};

  WiFiClient client;
  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(timeoutMs);
  http.setTimeout(std::max<uint16_t>(timeoutMs, 1200));

  // Do NOT add a manual Host header: HTTPClient emits `Host: <ip>:<port>` automatically,
  // and StarPilot rejects duplicate Host headers with 403.
  if (!http.begin(client, ip.c_str(), port, "/api/auth/session", false)) {
    return false;
  }

  const char* collect[] = {"Set-Cookie"};
  http.collectHeaders(collect, 1);

  const int status = http.GET();
  if (status != 200) {
    http.end();
    return false;
  }

  const String body = http.getString();
  const String setCookie = http.header("Set-Cookie");
  http.end();

  outSession = parseSessionResponse(body.c_str());
  if (!outSession.isGalaxyServer) {
    return false;
  }
  if (setCookie.length() > 0) {
    outCookie = parseSessionCookie(setCookie.c_str());
  }
  return true;
}

bool GalaxyDiscovery::ensureMdnsStarted(uint32_t wifiGeneration) {
  if (mdnsReady_ && mdnsWifiGen_ == wifiGeneration) {
    return true;
  }
  if (mdnsReady_) {
    MDNS.end();
    mdnsReady_ = false;
  }
  if (!MDNS.begin("starpilot-remote")) {
    Serial.println("[disc] MDNS.begin() failed.");
    return false;
  }
  mdnsReady_ = true;
  mdnsWifiGen_ = wifiGeneration;
  return true;
}

bool GalaxyDiscovery::tryCachedIp(const std::string& ssid,
                                  uint16_t port,
                                  uint16_t timeoutMs,
                                  GalaxyTarget& outTarget) {
  std::string cachedIp;
  uint16_t cachedPort = port;
  if (!loadCachedIp(ssid, cachedIp, cachedPort)) {
    return false;
  }
  if (cachedPort == 0) {
    cachedPort = port;
  }

  Serial.printf("[disc] Probing NVS cached IP %s:%u...\n", cachedIp.c_str(), cachedPort);
  SessionInfo session;
  SessionCookie cookie;
  if (probeGalaxyHttp(cachedIp, cachedPort, timeoutMs, session, cookie)) {
    outTarget = makeLanTarget(cachedIp, cachedPort, "nvs_cache", session, cookie);
    Serial.printf("[disc] Verified cached StarPilot Galaxy at %s:%u\n",
                  cachedIp.c_str(), cachedPort);
    return true;
  }
  Serial.println("[disc] Cached IP no longer reachable; running discovery.");
  return false;
}

bool GalaxyDiscovery::tryMdnsService(uint16_t fallbackPort,
                                     uint16_t timeoutMs,
                                     GalaxyTarget& outTarget) {
  // Matches openpilot/starpilot/galaxy_bluetooth/bridge/lan_discovery.py:
  //   SERVICE = '_sp-galaxy._tcp.local.'  PORT = 8082  TXT = {'protocol': 'galaxy-lan-1'}
  Serial.println("[disc] Browsing mDNS service _sp-galaxy._tcp...");
  const int count = MDNS.queryService("sp-galaxy", "tcp");
  if (count <= 0) {
    Serial.println("[disc] No _sp-galaxy._tcp services found.");
    return false;
  }

  for (int i = 0; i < count; ++i) {
    IPAddress ipAddr = MDNS.address(i);
    const uint32_t ipHost = ipAddressToHostOrder(ipAddr);
    if (ipHost == 0 || !isPrivateLanIp(ipHost)) {
      continue;
    }
    const std::string ipStr = ipv4ToString(ipHost);
    const uint16_t svcPort = MDNS.port(i) > 0 ? MDNS.port(i) : fallbackPort;
    const String proto = MDNS.txt(i, "protocol");
    Serial.printf("[disc] Found _sp-galaxy._tcp #%d: %s:%u (host=%s, protocol=%s)\n",
                  i, ipStr.c_str(), svcPort, MDNS.hostname(i).c_str(), proto.c_str());

    SessionInfo session;
    SessionCookie cookie;
    if (probeGalaxyHttp(ipStr, svcPort, timeoutMs, session, cookie)) {
      outTarget = makeLanTarget(ipStr, svcPort, "mdns_service", session, cookie);
      Serial.printf("[disc] Verified StarPilot Galaxy via _sp-galaxy._tcp at %s:%u\n",
                    ipStr.c_str(), svcPort);
      return true;
    }
  }
  return false;
}

bool GalaxyDiscovery::tryMdnsHostnames(uint16_t port,
                                       uint16_t timeoutMs,
                                       GalaxyTarget& outTarget) {
  // Matches openpilot/starpilot/galaxy/mdns.py:
  //   NAMES = ('galaxy.local',) + tuple(f'galaxy-{n}.local' for n in range(2, 10))
  static const char* kHostCandidates[] = {
      "galaxy",   "galaxy-2", "galaxy-3", "galaxy-4", "galaxy-5",
      "galaxy-6", "galaxy-7", "galaxy-8", "galaxy-9",
  };

  Serial.println("[disc] Resolving mDNS hostnames (galaxy.local .. galaxy-9.local)...");
  for (size_t i = 0; i < sizeof(kHostCandidates) / sizeof(kHostCandidates[0]); ++i) {
    const uint32_t queryTimeout = (i == 0) ? 1500 : 500;
    IPAddress resolved = MDNS.queryHost(kHostCandidates[i], queryTimeout);
    const uint32_t ipHost = ipAddressToHostOrder(resolved);
    if (ipHost == 0 || !isPrivateLanIp(ipHost)) {
      continue;
    }
    const std::string ipStr = ipv4ToString(ipHost);
    Serial.printf("[disc] Resolved %s.local -> %s; probing...\n", kHostCandidates[i], ipStr.c_str());

    SessionInfo session;
    SessionCookie cookie;
    if (probeGalaxyHttp(ipStr, port, timeoutMs, session, cookie)) {
      outTarget = makeLanTarget(ipStr, port, std::string("mdns_host:") + kHostCandidates[i] + ".local",
                                session, cookie);
      Serial.printf("[disc] Verified StarPilot Galaxy at %s:%u\n", ipStr.c_str(), port);
      return true;
    }
  }
  return false;
}

bool GalaxyDiscovery::tryGatewayAndHotspot(const WifiManager& wifi,
                                           uint16_t port,
                                           uint16_t timeoutMs,
                                           GalaxyTarget& outTarget) {
  std::vector<uint32_t> quickTargets;
  const uint32_t gw = wifi.gatewayIpHostOrder();
  if (gw != 0 && isPrivateLanIp(gw)) {
    quickTargets.push_back(gw);
  }
  // Known StarPilot Galaxy hotspot IP (172.31.254.1) when joined to TheGalaxy-XXXX.
  constexpr uint32_t kHotspotIp = (172u << 24) | (31u << 16) | (254u << 8) | 1u;
  const uint32_t localIp = wifi.localIpHostOrder();
  if ((localIp & 0xFFFFFF00u) == (kHotspotIp & 0xFFFFFF00u) &&
      std::find(quickTargets.begin(), quickTargets.end(), kHotspotIp) == quickTargets.end()) {
    quickTargets.push_back(kHotspotIp);
  }

  for (uint32_t ip : quickTargets) {
    const std::string ipStr = ipv4ToString(ip);
    Serial.printf("[disc] Probing gateway/hotspot %s:%u...\n", ipStr.c_str(), port);
    SessionInfo session;
    SessionCookie cookie;
    if (probeGalaxyHttp(ipStr, port, timeoutMs, session, cookie)) {
      outTarget = makeLanTarget(ipStr, port, "gateway_hotspot", session, cookie);
      Serial.printf("[disc] Verified StarPilot Galaxy at %s:%u\n", ipStr.c_str(), port);
      return true;
    }
  }
  return false;
}

bool GalaxyDiscovery::trySubnetScan(const WifiManager& wifi,
                                    uint16_t port,
                                    uint16_t timeoutMs,
                                    GalaxyTarget& outTarget) {
  const std::vector<uint32_t> candidates = buildSubnetCandidates(
      wifi.localIpHostOrder(), wifi.subnetMaskHostOrder(), wifi.gatewayIpHostOrder());

  if (candidates.empty()) {
    return false;
  }

  Serial.printf("[disc] Starting parallel subnet scan (%u hosts on port %u, batch=%u, timeout=%ums)...\n",
                static_cast<unsigned>(candidates.size()), port,
                static_cast<unsigned>(kParallelScanBatch), timeoutMs);
  const uint32_t scanStart = millis();

  for (size_t offset = 0; offset < candidates.size(); offset += kParallelScanBatch) {
    if (!wifi.isConnected()) {
      Serial.println("[disc] Wi-Fi dropped during subnet scan.");
      return false;
    }

    const size_t end = std::min(offset + kParallelScanBatch, candidates.size());
    std::vector<uint32_t> batch(candidates.begin() + offset, candidates.begin() + end);
    std::vector<uint32_t> openIps = tcpScanBatch(batch, port, timeoutMs);

    for (uint32_t openIp : openIps) {
      const std::string ipStr = ipv4ToString(openIp);
      Serial.printf("[disc] Port %u open on %s; verifying StarPilot API...\n", port, ipStr.c_str());
      SessionInfo session;
      SessionCookie cookie;
      if (probeGalaxyHttp(ipStr, port, std::max<uint16_t>(timeoutMs, 1000), session, cookie)) {
        outTarget = makeLanTarget(ipStr, port, "subnet_scan", session, cookie);
        Serial.printf("[disc] Found StarPilot Galaxy at %s:%u in %u ms\n",
                      ipStr.c_str(), port, static_cast<unsigned>(millis() - scanStart));
        return true;
      }
    }
    yield();
  }

  Serial.printf("[disc] Subnet scan finished in %u ms; no StarPilot server found.\n",
                static_cast<unsigned>(millis() - scanStart));
  return false;
}

std::string GalaxyDiscovery::ssidCacheKey(const std::string& ssid) {
  // NVS keys must be <= 15 characters; use FNV-1a 32-bit hash of the SSID.
  uint32_t hash = 2166136261u;
  for (unsigned char c : ssid) {
    hash ^= c;
    hash *= 16777619u;
  }
  char buf[16];
  std::snprintf(buf, sizeof(buf), "ip_%08lx", static_cast<unsigned long>(hash));
  return std::string(buf);
}

void GalaxyDiscovery::saveCachedIp(const std::string& ssid, const std::string& ip, uint16_t port) {
  if (ssid.empty() || ip.empty()) {
    return;
  }
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, /*readOnly=*/false)) {
    return;
  }
  const std::string key = ssidCacheKey(ssid);
  const std::string value = ip + ":" + std::to_string(port);
  prefs.putString(key.c_str(), value.c_str());
  prefs.end();
}

bool GalaxyDiscovery::loadCachedIp(const std::string& ssid, std::string& outIp, uint16_t& outPort) {
  if (ssid.empty()) {
    return false;
  }
  Preferences prefs;
  if (!prefs.begin(kPrefsNamespace, /*readOnly=*/true)) {
    return false;
  }
  const std::string key = ssidCacheKey(ssid);
  const String stored = prefs.getString(key.c_str(), "");
  prefs.end();

  if (stored.isEmpty()) {
    return false;
  }
  std::string raw = stored.c_str();
  size_t colon = raw.rfind(':');
  if (colon == std::string::npos) {
    outIp = raw;
    return !outIp.empty();
  }
  outIp = raw.substr(0, colon);
  long p = std::strtol(raw.substr(colon + 1).c_str(), nullptr, 10);
  if (p > 0 && p <= 65535) {
    outPort = static_cast<uint16_t>(p);
  }
  return !outIp.empty();
}

void GalaxyDiscovery::clearCache() {
  Preferences prefs;
  if (prefs.begin(kPrefsNamespace, /*readOnly=*/false)) {
    prefs.clear();
    prefs.end();
    Serial.println("[disc] Cleared NVS discovery cache.");
  }
}

}  // namespace starpilot
