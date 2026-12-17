#include "config_store.h"

#include <ArduinoJson.h>

#ifndef STARPILOT_NATIVE_TEST
#include <Arduino.h>
#include <LittleFS.h>
#include <SD_MMC.h>

#include "board_pins.h"
#endif

namespace starpilot {

namespace {

constexpr const char* kConfigPath = "/config.json";
constexpr size_t kMaxConfigBytes = 8192;

void appendUniqueNetwork(std::vector<WifiCredential>& list,
                         const std::string& ssid,
                         const std::string& password) {
  if (ssid.empty()) {
    return;
  }
  for (const auto& existing : list) {
    if (existing.ssid == ssid) {
      return;
    }
  }
  list.push_back(WifiCredential{ssid, password});
}

}  // namespace

const char* configSourceName(ConfigSource source) {
  switch (source) {
    case ConfigSource::SdCard:   return "microSD (/config.json)";
    case ConfigSource::LittleFs: return "LittleFS (/config.json)";
    case ConfigSource::None:
    default:                     return "none";
  }
}

bool parseDeviceConfigJson(const std::string& jsonText,
                           DeviceConfig& outConfig,
                           std::string& outError) {
  outConfig = DeviceConfig{};
  outError.clear();

  if (jsonText.empty()) {
    outError = "Config file is empty";
    return false;
  }
  if (jsonText.size() > kMaxConfigBytes) {
    outError = "Config file exceeds 8 KiB limit";
    return false;
  }

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, jsonText);
  if (err) {
    outError = std::string("Invalid JSON in config file: ") + err.c_str();
    return false;
  }

  if (!doc.is<JsonObject>()) {
    outError = "Config root must be a JSON object";
    return false;
  }

  // Primary Wi-Fi credentials: "wifi": { "ssid": "...", "password": "..." }
  if (doc["wifi"].is<JsonObject>()) {
    JsonObject wifiObj = doc["wifi"].as<JsonObject>();
    const char* ssid = wifiObj["ssid"] | "";
    const char* pass = wifiObj["password"] | "";
    appendUniqueNetwork(outConfig.wifiNetworks, ssid, pass);
  }

  // Optional fallback Wi-Fi networks: "wifi_networks": [ { "ssid": "...", "password": "..." }, ... ]
  if (doc["wifi_networks"].is<JsonArray>()) {
    for (JsonVariant item : doc["wifi_networks"].as<JsonArray>()) {
      if (!item.is<JsonObject>()) {
        continue;
      }
      const char* ssid = item["ssid"] | "";
      const char* pass = item["password"] | "";
      appendUniqueNetwork(outConfig.wifiNetworks, ssid, pass);
    }
  }

  // Convenience support for flat top-level "ssid" / "password" keys.
  if (doc["ssid"].is<const char*>()) {
    const char* ssid = doc["ssid"] | "";
    const char* pass = doc["password"] | "";
    appendUniqueNetwork(outConfig.wifiNetworks, ssid, pass);
  }

  if (outConfig.wifiNetworks.empty()) {
    outError = "No Wi-Fi SSID configured (expected wifi.ssid or wifi_networks[])";
    return false;
  }

  // Galaxy auth & target settings.
  if (doc["galaxy"].is<JsonObject>()) {
    JsonObject g = doc["galaxy"].as<JsonObject>();
    outConfig.galaxy.password = g["password"] | "";
    outConfig.galaxy.host = g["host"] | "";
    uint32_t port = g["port"] | 8082u;
    outConfig.galaxy.port = (port > 0 && port <= 65535) ? static_cast<uint16_t>(port) : 8082;
    outConfig.galaxy.reverseProxyUrl = g["reverse_proxy_url"] | "";
    outConfig.galaxy.gatewayCookie = g["gateway_cookie"] | "";
  }

  // Discovery tuning.
  if (doc["discovery"].is<JsonObject>()) {
    JsonObject d = doc["discovery"].as<JsonObject>();
    outConfig.discovery.enableMdns = d["enable_mdns"] | true;
    outConfig.discovery.enableSubnetScan = d["enable_subnet_scan"] | true;
    uint32_t timeoutMs = d["probe_timeout_ms"] | 450u;
    if (timeoutMs < 150) timeoutMs = 150;
    if (timeoutMs > 3000) timeoutMs = 3000;
    outConfig.discovery.probeTimeoutMs = static_cast<uint16_t>(timeoutMs);

    uint32_t intervalS = d["rediscover_interval_s"] | 300u;
    if (intervalS < 30) intervalS = 30;
    outConfig.discovery.rediscoverIntervalS = intervalS;
  }

  return true;
}

#ifndef STARPILOT_NATIVE_TEST
namespace {

bool readFileToString(fs::FS& fs, const char* path, std::string& outContent, std::string& outError) {
  File file = fs.open(path, FILE_READ);
  if (!file || file.isDirectory()) {
    outError = std::string("File not found: ") + path;
    return false;
  }
  const size_t size = file.size();
  if (size == 0) {
    file.close();
    outError = std::string("File is empty: ") + path;
    return false;
  }
  if (size > kMaxConfigBytes) {
    file.close();
    outError = std::string("File too large: ") + path;
    return false;
  }
  outContent.resize(size);
  const size_t readBytes = file.readBytes(&outContent[0], size);
  file.close();
  outContent.resize(readBytes);
  return true;
}

bool tryLoadFromSd(DeviceConfig& outConfig, std::string& outError) {
  // Waveshare ESP32-S3-ePaper-1.54 uses 1-bit SDMMC: CLK=39, CMD=41, D0=40.
  SD_MMC.end();
  if (!SD_MMC.setPins(BoardPins::SD_CLK, BoardPins::SD_CMD, BoardPins::SD_D0)) {
    outError = "SD_MMC.setPins failed";
    return false;
  }
  // mode1bit = true, format_if_mount_failed = false
  if (!SD_MMC.begin("/sdcard", true, false, SDMMC_FREQ_DEFAULT)) {
    outError = "No microSD card inserted or FAT32 mount failed";
    return false;
  }

  std::string content;
  const bool ok = readFileToString(SD_MMC, kConfigPath, content, outError);
  // Keep SD card mounted only when needed, or unmount cleanly to save power on battery.
  SD_MMC.end();

  if (!ok) {
    return false;
  }
  if (!parseDeviceConfigJson(content, outConfig, outError)) {
    return false;
  }
  outConfig.source = ConfigSource::SdCard;
  return true;
}

bool tryLoadFromLittleFs(DeviceConfig& outConfig, std::string& outError) {
  if (!LittleFS.begin(true)) {
    outError = "LittleFS mount failed";
    return false;
  }

  std::string content;
  const bool ok = readFileToString(LittleFS, kConfigPath, content, outError);
  if (!ok) {
    return false;
  }
  if (!parseDeviceConfigJson(content, outConfig, outError)) {
    return false;
  }
  outConfig.source = ConfigSource::LittleFs;
  return true;
}

}  // namespace

bool loadDeviceConfig(DeviceConfig& outConfig, std::string& outError) {
  std::string sdErr;
  Serial.println("[config] Checking microSD card (/config.json)...");
  if (tryLoadFromSd(outConfig, sdErr)) {
    Serial.printf("[config] Loaded from microSD (%u Wi-Fi network(s))\n",
                  static_cast<unsigned>(outConfig.wifiNetworks.size()));
    return true;
  }
  Serial.printf("[config] microSD skipped (%s); falling back to LittleFS...\n", sdErr.c_str());

  std::string fsErr;
  if (tryLoadFromLittleFs(outConfig, fsErr)) {
    Serial.printf("[config] Loaded from LittleFS (%u Wi-Fi network(s))\n",
                  static_cast<unsigned>(outConfig.wifiNetworks.size()));
    return true;
  }

  outError = "SD: " + sdErr + " | LittleFS: " + fsErr;
  Serial.printf("[config] ERROR: %s\n", outError.c_str());
  return false;
}
#endif

}  // namespace starpilot
