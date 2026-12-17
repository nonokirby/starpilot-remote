#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace starpilot {

struct WifiCredential {
  std::string ssid;
  std::string password;
};

struct GalaxyAuthConfig {
  // Optional Galaxy password (used for POST /api/auth/login when required,
  // e.g., reverse proxy or non-passwordless auth paths).
  std::string password;

  // Optional explicit IP or hostname override. Leave empty for automatic LAN discovery.
  std::string host;

  // Galaxy HTTP port (StarPilot default is 8082).
  uint16_t port = 8082;

  // Optional HTTPS reverse proxy origin (e.g., "https://galaxy.example.com").
  // When set, requests target the proxy over HTTPS using password-backed login.
  std::string reverseProxyUrl;

  // Optional pre-paired gateway cookie value (if ever needed for gateway transport).
  std::string gatewayCookie;
};

struct DiscoveryConfig {
  bool enableMdns = true;
  bool enableSubnetScan = true;
  uint16_t probeTimeoutMs = 450;
  uint32_t rediscoverIntervalS = 300;
};

enum class ConfigSource {
  None,
  SdCard,
  LittleFs,
};

struct DeviceConfig {
  // Ordered list of Wi-Fi networks to try.
  // Loaded from "wifi" (primary) followed by any entries in "wifi_networks".
  std::vector<WifiCredential> wifiNetworks;
  GalaxyAuthConfig galaxy;
  DiscoveryConfig discovery;
  ConfigSource source = ConfigSource::None;

  bool hasWifi() const { return !wifiNetworks.empty(); }
};

const char* configSourceName(ConfigSource source);

// Pure JSON parser for /config.json content (used on ESP32 and host tests).
bool parseDeviceConfigJson(const std::string& jsonText, DeviceConfig& outConfig, std::string& outError);

#ifndef STARPILOT_NATIVE_TEST
// Loads /config.json from microSD card first (1-bit SDMMC), falling back to
// internal flash LittleFS (/config.json). Returns true if a valid config loaded.
bool loadDeviceConfig(DeviceConfig& outConfig, std::string& outError);
#endif

}  // namespace starpilot
