#include <Arduino.h>

#include <string>

#include "board_pins.h"
#include "config_store.h"
#include "galaxy_client.h"
#include "galaxy_discovery.h"
#include "wifi_manager.h"

namespace {

starpilot::DeviceConfig gConfig;
bool gConfigLoaded = false;

starpilot::WifiManager gWifi;
starpilot::GalaxyDiscovery gDiscovery;
starpilot::GalaxyClient gGalaxy;

uint32_t gDiscoveredWifiGen = 0;
uint32_t gLastDiscoveryAttemptMs = 0;
uint32_t gNextDiscoveryRetryMs = 0;
std::string gDeviceName;

String gSerialBuffer;

float readBatteryVolts() {
  // Waveshare ESP32-S3-ePaper-1.54 uses a 200k/200k divider on GPIO4 (VBAT = VADC * 2).
  uint32_t mv = analogReadMilliVolts(BoardPins::BAT_ADC);
  return (static_cast<float>(mv) * 2.0f) / 1000.0f;
}

void printHelp() {
  Serial.println("\n--- StarPilot Remote Network Stack Commands ---");
  Serial.println("  status                 Show Wi-Fi, discovery, auth & battery status");
  Serial.println("  discover               Force full StarPilot IP discovery (bypass NVS cache)");
  Serial.println("  auth                   Refresh /api/auth/session (or re-login)");
  Serial.println("  get <path>             Send authenticated GET (e.g. get /api/galaxy/device-name)");
  Serial.println("  post <path> [json]     Send authenticated POST (e.g. post /api/auth/logout {})");
  Serial.println("  delete <path>          Send authenticated DELETE");
  Serial.println("  clearcache             Clear NVS cached StarPilot IPs");
  Serial.println("  reload                 Reload /config.json (microSD -> LittleFS) & reconnect");
  Serial.println("  help                   Show this help");
  Serial.println("-----------------------------------------------\n");
}

void printStatus() {
  Serial.println("\n=== StarPilot Remote Status ===");
  Serial.printf("Config:       %s (%s)\n",
                gConfigLoaded ? "LOADED" : "MISSING",
                starpilot::configSourceName(gConfig.source));
  Serial.printf("Battery:      %.2f V\n", readBatteryVolts());
  if (gWifi.isConnected()) {
    Serial.printf("Wi-Fi:        CONNECTED  SSID='%s'  IP=%s  RSSI=%d dBm\n",
                  gWifi.currentSsid().c_str(),
                  gWifi.localIpString().c_str(),
                  static_cast<int>(gWifi.rssi()));
  } else {
    Serial.println("Wi-Fi:        DISCONNECTED");
  }

  if (gGalaxy.hasTarget()) {
    const auto& t = gGalaxy.target();
    Serial.printf("StarPilot:    %s://%s:%u  (via %s, reachable=%s)\n",
                  t.useHttps ? "https" : "http",
                  t.ip.c_str(),
                  t.port,
                  t.discoveredVia.c_str(),
                  gGalaxy.isTargetReachable() ? "yes" : "no");
    Serial.printf("Auth session: %s%s\n",
                  gGalaxy.isAuthenticated() ? "ACTIVE" : "NOT AUTHENTICATED",
                  gGalaxy.lastAuthError().empty()
                      ? ""
                      : (" (" + gGalaxy.lastAuthError() + ")").c_str());
    if (!gDeviceName.empty()) {
      Serial.printf("Comma name:   %s\n", gDeviceName.c_str());
    }
  } else {
    Serial.println("StarPilot:    NOT DISCOVERED");
  }
  Serial.println("===============================\n");
}

void runDiscoveryAndAuth(bool bypassCache) {
  if (!gWifi.isConnected()) {
    return;
  }

  gLastDiscoveryAttemptMs = millis();
  starpilot::GalaxyTarget target;
  if (gDiscovery.discover(gConfig, gWifi, target, bypassCache)) {
    gGalaxy.setTarget(target);
    gDiscoveredWifiGen = gWifi.connectionGeneration();
    gNextDiscoveryRetryMs = 0;

    if (gGalaxy.ensureSession(false)) {
      // Quick end-to-end authenticated API sanity check.
      starpilot::GalaxyResponse nameRes = gGalaxy.get("/api/galaxy/device-name");
      if (nameRes.ok()) {
        gDeviceName = nameRes.body;
        Serial.printf("[app] Ready! GET /api/galaxy/device-name -> %s\n", nameRes.body.c_str());
      } else {
        Serial.printf("[app] Authenticated, but /api/galaxy/device-name returned HTTP %d: %s\n",
                      nameRes.statusCode, nameRes.body.c_str());
      }
    } else {
      Serial.printf("[app] Target found, but auth failed: %s\n", gGalaxy.lastAuthError().c_str());
    }
  } else {
    // Retry discovery in 15 seconds if the StarPilot device wasn't online yet.
    gNextDiscoveryRetryMs = millis() + 15000;
  }
}

void loadAndStartNetwork() {
  std::string err;
  gConfigLoaded = starpilot::loadDeviceConfig(gConfig, err);
  gGalaxy.clearTarget();
  gDeviceName.clear();
  gDiscoveredWifiGen = 0;

  if (!gConfigLoaded) {
    Serial.println("[app] Place a valid config.json on a FAT32 microSD card or flash LittleFS.");
    Serial.println("[app] See data/config.example.json for the expected schema.");
    return;
  }

  gGalaxy.configure(gConfig.galaxy);
  gWifi.begin(gConfig);
  if (gWifi.isConnected()) {
    runDiscoveryAndAuth(false);
  }
}

void handleSerialCommand(String line) {
  line.trim();
  if (line.isEmpty()) {
    return;
  }

  const int firstSpace = line.indexOf(' ');
  const String cmd = (firstSpace < 0) ? line : line.substring(0, firstSpace);
  String rest = (firstSpace < 0) ? String("") : line.substring(firstSpace + 1);
  rest.trim();

  if (cmd.equalsIgnoreCase("help")) {
    printHelp();
  } else if (cmd.equalsIgnoreCase("status")) {
    printStatus();
  } else if (cmd.equalsIgnoreCase("discover")) {
    runDiscoveryAndAuth(/*bypassCache=*/true);
    printStatus();
  } else if (cmd.equalsIgnoreCase("auth")) {
    if (!gGalaxy.hasTarget()) {
      runDiscoveryAndAuth(false);
    } else {
      bool ok = gGalaxy.ensureSession(/*forceRefresh=*/true);
      Serial.printf("[app] Auth refresh: %s\n", ok ? "OK" : gGalaxy.lastAuthError().c_str());
    }
  } else if (cmd.equalsIgnoreCase("get")) {
    if (rest.isEmpty()) {
      Serial.println("Usage: get /api/...");
      return;
    }
    auto res = gGalaxy.get(rest.c_str());
    Serial.printf("[http] GET %s -> status=%d ok=%s\n%s\n",
                  rest.c_str(), res.statusCode, res.ok() ? "true" : "false",
                  res.body.empty() ? res.error.c_str() : res.body.c_str());
  } else if (cmd.equalsIgnoreCase("post")) {
    if (rest.isEmpty()) {
      Serial.println("Usage: post /api/... {\"key\":\"value\"}");
      return;
    }
    const int sep = rest.indexOf(' ');
    const String path = (sep < 0) ? rest : rest.substring(0, sep);
    String body = (sep < 0) ? String("{}") : rest.substring(sep + 1);
    body.trim();
    if (body.isEmpty()) body = "{}";

    auto res = gGalaxy.postJson(path.c_str(), body.c_str());
    Serial.printf("[http] POST %s -> status=%d ok=%s\n%s\n",
                  path.c_str(), res.statusCode, res.ok() ? "true" : "false",
                  res.body.empty() ? res.error.c_str() : res.body.c_str());
  } else if (cmd.equalsIgnoreCase("delete")) {
    if (rest.isEmpty()) {
      Serial.println("Usage: delete /api/...");
      return;
    }
    auto res = gGalaxy.del(rest.c_str());
    Serial.printf("[http] DELETE %s -> status=%d ok=%s\n%s\n",
                  rest.c_str(), res.statusCode, res.ok() ? "true" : "false",
                  res.body.empty() ? res.error.c_str() : res.body.c_str());
  } else if (cmd.equalsIgnoreCase("clearcache")) {
    gDiscovery.clearCache();
  } else if (cmd.equalsIgnoreCase("reload")) {
    loadAndStartNetwork();
    printStatus();
  } else {
    Serial.printf("Unknown command '%s'. Type 'help'.\n", cmd.c_str());
  }
}

void pollSerialConsole() {
  while (Serial.available() > 0) {
    char c = static_cast<char>(Serial.read());
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      handleSerialCommand(gSerialBuffer);
      gSerialBuffer = "";
    } else if (gSerialBuffer.length() < 512) {
      gSerialBuffer += c;
    }
  }
}

// Placeholder hook for future button -> StarPilot API action bindings.
// Once button actions are defined, call gGalaxy.postJson(...) / gGalaxy.get(...) here.
void onButtonAction(int buttonId) {
  Serial.printf("[btn] Button %d pressed (no API action bound yet)\n", buttonId);
}

}  // namespace

void setup() {
  // 1. Latch lithium battery power immediately so releasing PWR does not power off the board.
  pinMode(BoardPins::BAT_CONTROL, OUTPUT);
  digitalWrite(BoardPins::BAT_CONTROL, HIGH);

  pinMode(BoardPins::BOOT_BUTTON, INPUT_PULLUP);
  pinMode(BoardPins::PWR_BUTTON, INPUT_PULLUP);
  analogReadResolution(12);

  // 2. Start USB-C CDC Serial without blocking indefinitely when on battery.
  Serial.begin(115200);
  const uint32_t waitStart = millis();
  while (!Serial && (millis() - waitStart) < 1500) {
    delay(20);
  }

  Serial.println("\n==========================================");
  Serial.println(" StarPilot Remote (Waveshare ePaper 1.54 V2)");
  Serial.println(" Wi-Fi + Discovery + Galaxy Auth Stack");
  Serial.println("==========================================");

  // 3. Load /config.json (microSD first, LittleFS fallback) and bring up Wi-Fi + discovery.
  loadAndStartNetwork();
  printHelp();
  printStatus();

  (void)onButtonAction;  // Ready to wire up once button actions are specified.
}

void loop() {
  pollSerialConsole();

  if (!gConfigLoaded) {
    delay(50);
    return;
  }

  gWifi.loop();

  if (!gWifi.isConnected()) {
    delay(20);
    return;
  }

  const uint32_t now = millis();
  const bool wifiChanged = (gWifi.connectionGeneration() != gDiscoveredWifiGen);
  const bool targetLost = gGalaxy.hasTarget() && !gGalaxy.isTargetReachable();
  const bool retryDue = !gGalaxy.hasTarget() && gNextDiscoveryRetryMs != 0 &&
                        static_cast<int32_t>(now - gNextDiscoveryRetryMs) >= 0;
  const bool periodicRefreshDue =
      gGalaxy.hasTarget() &&
      (now - gLastDiscoveryAttemptMs) >= (gConfig.discovery.rediscoverIntervalS * 1000u) &&
      !gGalaxy.isAuthenticated();

  if (wifiChanged || targetLost || retryDue || periodicRefreshDue) {
    // Bypass NVS cache when a previously-working target became unreachable.
    runDiscoveryAndAuth(/*bypassCache=*/targetLost);
  }

  delay(10);
}
