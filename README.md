# StarPilot Remote (Waveshare ESP32-S3-ePaper-1.54 V2)

ESP32-S3 firmware that connects to Wi-Fi, automatically discovers your StarPilot Galaxy device on the current network, manages authenticated StarPilot sessions, and exposes a clean API client (`get`, `postJson`, `del`) ready for physical button bindings.

## Hardware Target
- **Board:** Waveshare `ESP32-S3-ePaper-1.54` **V2** (`ESP32-S3-PICO-1-N8R8`, 8MB Quad Flash, 8MB Octal PSRAM)
- **Battery Latch:** `GPIO17` is driven `HIGH` at the start of `setup()` so the board remains powered on lithium battery after releasing `PWR`.
- **MicroSD (TF) Card:** 1-bit SDMMC (`CLK=GPIO39`, `CMD=GPIO41`, `D0=GPIO40`), FAT32 formatted.

## Configuration File (`/config.json`)
On boot, the firmware checks **`/config.json` on the microSD card first**, and if absent, falls back to **`/config.json` in internal flash (LittleFS)**.

Copy `data/config.example.json` to `data/config.json` (or onto the root of a FAT32 microSD card as `config.json`) and edit it:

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

### Config Fields
- `wifi` & `wifi_networks`: Primary Wi-Fi credentials plus optional fallback networks (for example, both home Wi-Fi and your comma's `TheGalaxy-XXXX` hotspot). When multiple networks are listed, the ESP32 scans and connects to the strongest visible configured SSID.
- `galaxy.password`: Optional Galaxy password. Direct LAN/hotspot connections to StarPilot Galaxy authenticate automatically via `GET /api/auth/session`; set `galaxy.password` if connecting through a reverse proxy or any path requiring `POST /api/auth/login`.
- `galaxy.host`: Leave `""` for automatic discovery, or set an IP/hostname to pin a fixed device.
- `galaxy.port`: StarPilot Galaxy HTTP port (default `8082`).
- `galaxy.reverse_proxy_url`: Optional external HTTPS origin (e.g., `https://galaxy.example.com`) if using StarPilot's reverse proxy feature.

## How StarPilot IP Discovery Works
When connected to Wi-Fi, `GalaxyDiscovery` finds and verifies the StarPilot Galaxy server in this order:
1. **Reverse proxy override** (`galaxy.reverse_proxy_url`, if configured).
2. **Explicit host override** (`galaxy.host`, if configured).
3. **Per-SSID NVS cache** (instant verification of the last-known IP for the current Wi-Fi SSID).
4. **DNS-SD / Bonjour browse** for `_sp-galaxy._tcp.local.` (advertised by StarPilot `lan_discovery.py`).
5. **mDNS hostnames** `galaxy.local` through `galaxy-9.local` (advertised by StarPilot `mdns.py`).
6. **Gateway & Hotspot IP** (`WiFi.gatewayIP()` and `172.31.254.1` on `TheGalaxy-XXXX`).
7. **Parallel `/24` subnet scan fallback** (16 concurrent non-blocking LwIP TCP probes on port `8082`, verifying candidates via `GET /api/auth/session`).

Every LAN candidate is verified by checking that `GET /api/auth/session` returns HTTP 200 with valid StarPilot session JSON (`authenticated` + `localAccess`/`state`).

## StarPilot Galaxy Protocol Compliance
Matches `openpilot/starpilot/galaxy/server.py`:
- Sends a single exact `Host: <ip>:<port>` header (never duplicated).
- Sends `Origin: http://<ip>:<port>` (or `https://<host>`) on all `POST` / `DELETE` requests.
- Sends exact lowercase `Content-Type: application/json` and explicit `Content-Length` (non-chunked) on JSON `POST` requests.
- Tracks the `galaxy_session` HttpOnly cookie, refreshes proactively before the 30-minute lifetime expires, and automatically re-authenticates + retries once on HTTP `401`.

## Build & Flash (PlatformIO)

```bash
# 1. Build & flash firmware over USB-C
pio run -e waveshare_epaper_154_v2 -t upload

# 2. (Optional, if not using microSD) Flash data/config.json into internal LittleFS
pio run -e waveshare_epaper_154_v2 -t uploadfs

# 3. Open USB serial monitor (115200 baud) to test discovery & API calls
pio device monitor
```

### Serial Test Commands
Once connected to the serial monitor, type:
- `status` — show config source, battery voltage, Wi-Fi IP/RSSI, discovered StarPilot IP, and session state
- `discover` — force full re-discovery (bypassing NVS cache)
- `auth` — refresh session / re-login
- `get /api/galaxy/device-name` — run a live authenticated GET request
- `post <path> <json>` — run a live authenticated POST request
- `clearcache` / `reload` / `help`
