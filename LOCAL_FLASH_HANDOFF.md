# Local Agent Handoff: Build, Configure, & Flash StarPilot Remote (ESP32-S3)

Use this document as instructions for a **local** coding agent on the PC where the ESP32-S3 is connected over USB-C.

---

## Goal
Clone the `starpilot-remote` firmware repository, configure Wi-Fi/StarPilot credentials on the device, build & flash the firmware to the connected **Waveshare ESP32-S3-ePaper-1.54 V2**, and verify Wi-Fi connection, automatic StarPilot Galaxy IP discovery, and authenticated API calls over the USB serial console.

> **Scope note:** Only the config loader, Wi-Fi manager, automatic StarPilot Galaxy discovery, and authenticated HTTP API client are implemented so far. Physical button actions and the e-Paper UI will be added after this network stack is verified on hardware.

---

## Repository & Hardware Summary
- **GitHub Repo:** `https://github.com/nonokirby/starpilot-remote.git`
- **Board:** Waveshare `ESP32-S3-ePaper-1.54` **V2** (`ESP32-S3-PICO-1-N8R8`, 8 MB Quad Flash, 8 MB Octal PSRAM, native USB-C CDC)
- **Framework:** PlatformIO + Arduino-ESP32 (`pioarduino/platform-espressif32`)
- **PlatformIO Environment:** `waveshare_epaper_154_v2`
- **Config File Loading Order:**
  1. `/config.json` on a FAT32-formatted microSD (TF) card (1-bit SDMMC: `CLK=39`, `CMD=41`, `D0=40`)
  2. Fallback to `/config.json` on internal flash (`LittleFS`, uploaded from `data/config.json`)
- **Battery Power Latch:** `GPIO17` (`BAT_CONTROL`) is driven `HIGH` at the start of `setup()` so the board stays powered on battery after releasing `PWR`.

---

## Step-by-Step Instructions for the Local Agent

### 1. Clone the Repository & Check Toolchain
```bash
git clone https://github.com/nonokirby/starpilot-remote.git
cd starpilot-remote
```
Check that PlatformIO (`pio`) is installed:
```bash
pio --version
```
If `pio` is not installed, install it (e.g., `pip install -U platformio` or via PlatformIO Core installer) before continuing.

### 2. Detect the Connected ESP32-S3 Serial Port
```bash
pio device list
```
- Look for an Espressif USB JTAG/serial debug unit (e.g., `COM*` on Windows, `/dev/ttyACM*` on Linux, `/dev/cu.usbmodem*` on macOS).
- If no port appears or flashing fails to connect, ask the user to **hold the side `BOOT` button (`GPIO0`), unplug/re-plug USB-C (or power-cycle), then release `BOOT`** to enter ESP32-S3 ROM download mode.

### 3. Build the Firmware First
```bash
pio run -e waveshare_epaper_154_v2
```
- The firmware was written and unit-tested natively (`test/test_galaxy_protocol.cpp`), but has **not yet been compiled with the ESP32-S3 PlatformIO toolchain**.
- If `pioarduino` pulls a newer Arduino-ESP32 core (e.g., 4.x vs 3.x) and any minor header/API mismatch surfaces during compilation (such as `ESPmDNS`, `HTTPClient`, `NetworkClientSecure`, or `SD_MMC`), fix it cleanly and re-run `pio run -e waveshare_epaper_154_v2` until the build succeeds with zero errors.

### 4. Set Up `/config.json` (Ask the User First)
Before flashing the filesystem, ask the user:
1. Whether they want to put `config.json` on a **microSD card** or flash it to **internal flash (LittleFS)**.
2. Their **Wi-Fi SSID and password** (and optionally a second network such as their comma's `TheGalaxy-XXXX` hotspot).
3. Whether they need a **`galaxy.password`** (direct LAN/hotspot connections to StarPilot Galaxy authenticate automatically via `GET /api/auth/session`; a password is only needed for reverse proxy or password-enforced paths) or an explicit `galaxy.host` / `galaxy.reverse_proxy_url`.

Create `data/config.json` (this file is in `.gitignore` — **never commit it**) based on `data/config.example.json`:
```json
{
  "wifi": {
    "ssid": "YOUR_WIFI_SSID",
    "password": "YOUR_WIFI_PASSWORD"
  },
  "wifi_networks": [
    {
      "ssid": "TheGalaxy-XXXX",
      "password": "YOUR_GALAXY_HOTSPOT_PASSWORD"
    }
  ],
  "galaxy": {
    "password": "",
    "host": "",
    "port": 8082,
    "reverse_proxy_url": "",
    "gateway_cookie": ""
  },
  "discovery": {
    "enable_mdns": true,
    "enable_subnet_scan": true,
    "probe_timeout_ms": 450,
    "rediscover_interval_s": 300
  }
}
```
- Remove unused placeholder entries from `wifi_networks` (e.g., set `"wifi_networks": []` if only using one network).

### 5. Flash Firmware (and Optional LittleFS Config)
```bash
# Flash application firmware (add --upload-port <PORT> if multiple serial ports exist)
pio run -e waveshare_epaper_154_v2 -t upload

# Only if using internal flash LittleFS instead of a microSD card:
pio run -e waveshare_epaper_154_v2 -t uploadfs
```
> If you flashed in manual `BOOT` download mode, ask the user to press reset / replug USB-C so the ESP32-S3 boots into the application normally.

### 6. Verify Over USB Serial Monitor (115200 baud)
Open a serial connection (e.g., `pio device monitor -b 115200` or a quick Python `pyserial` read/write check) and verify these log lines:
1. `[config] Loaded from microSD` or `[config] Loaded from LittleFS`
2. `[wifi] Connected! SSID='...' IP=... RSSI=...`
3. `[disc] Verified StarPilot Galaxy ... at <ip>:8082` (discovery checks: override → per-SSID NVS cache → `_sp-galaxy._tcp` mDNS service → `galaxy.local`..`galaxy-9.local` → gateway/`172.31.254.1` → parallel `/24` port 8082 scan)
4. `[galaxy] Session active` / `Adopted verified local session`
5. `[app] Ready! GET /api/galaxy/device-name -> {"name":"..."}`

#### Built-In Serial Test Commands
You can send these commands over serial (`115200` baud, newline-terminated) to inspect and test the stack:
- `status` — prints config source, battery voltage, Wi-Fi status/IP/RSSI, discovered StarPilot IP/method, auth state, and comma device name
- `discover` — forces full re-discovery (bypasses NVS cache)
- `auth` — forces session refresh / password login
- `get /api/galaxy/device-name` — sends an authenticated `GET`
- `post <path> <json>` — sends an authenticated `POST` with StarPilot-required `Origin` + exact `Content-Type: application/json`
- `clearcache` — clears NVS cached StarPilot IPs
- `reload` — reloads `/config.json` and reconnects

---

## StarPilot Galaxy Protocol Notes (Reference)
If debugging HTTP 401/403/415 responses from StarPilot (`openpilot/starpilot/galaxy/server.py`):
- **Single `Host` header:** `HTTPClient` emits `Host: <ip>:8082` automatically; never add a second `Host` header (duplicate `Host` returns `403 Ambiguous request origin`).
- **`Origin` header on mutations:** All `POST` and `DELETE` requests must send `Origin: http://<ip>:8082` (or `https://<proxy-host>`).
- **Exact `Content-Type`:** JSON `POST` requests must send lowercase `application/json` (no `; charset=utf-8`) and explicit non-zero `Content-Length` (use `{}` for empty payloads).
- **Session cookie:** `galaxy_session=<token>` (`HttpOnly`, 30-minute lifetime); `GalaxyClient` refreshes automatically before expiry and retries once on HTTP `401`.
