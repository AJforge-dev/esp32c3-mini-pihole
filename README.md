# ESP32-C3 SuperMini — Mini Pi-hole (DNS Ad Blocker + USB OTG & OTA Studio)

Turn a **$2 ESP32-C3 SuperMini** into a lightweight, network-wide DNS ad blocker (**Mini Pi-hole**) with:

- **Zero-IDE Browser Flashing (USB / OTG):** Flash precompiled firmware or custom `.bin` files straight from Chrome/Edge or Android USB OTG using `esptool-js` + Web Serial / WebUSB CDC-ACM polyfill.
- **USB Modem / CDC Serial Provisioning:** Configure Wi-Fi SSID, password, static IP, and upstream DNS over USB Serial (`115200` baud) — saved to ESP32 NVS flash without recompiling.
- **Built-in Web OTA (`/update`):** Upload future `.bin` firmware updates Over-The-Air directly from the ESP32-C3 dashboard.
- **Captive Setup AP Fallback:** Boots into `MiniPiHole-Setup` (`192.168.4.1`) if Wi-Fi is unconfigured or unreachable.
- **Live DNS Dashboard (Port 80):** Tracks total queries, blocked count, blocked %, uptime, heap/RSSI, recent query log, 5-minute pause/resume, and custom domain blocking.

## Project Structure

```
esp32c3-mini-pihole/
├── firmware/
│   └── MiniPiHole_ESP32C3/
│       ├── MiniPiHole_ESP32C3.ino   # Arduino entrypoint
│       ├── MiniPiHole.h             # Firmware declarations & version
│       └── MiniPiHole.cpp           # DNS proxy, NVS config, USB CDC CLI, Web UI & OTA
└── web/
    ├── index.html                   # OTG Web Flasher & USB Serial Provisioner UI
    ├── src/main.js                  # esptool-js flasher + Web Serial/WebUSB OTG client
    ├── src/style.css                # Modern responsive light/dark CSS
    ├── public/firmware/             # Precompiled ESP32-C3 binaries (v1.2.0)
    └── vercel.json                  # Vercel deployment & CORS headers
```

## Quick Start

### Option A: One-Click USB / OTG Flash (No IDE Needed)
1. Open the live Web Flasher at **https://esp32c3-mini-pihole.vercel.app** in Chrome or Edge (Desktop or Android via USB OTG).
2. Click **Connect & Flash via USB / OTG**.
3. Click **Connect USB Serial (115200)** and enter your Wi-Fi & Static IP settings.
4. Set your router's DHCP Primary DNS to your ESP32-C3 IP (default `192.168.1.53`).

### Option B: Compile via Arduino IDE / CLI
- **Board:** `ESP32C3 Dev Module`
- **USB CDC On Boot:** `Enabled`
- **Flash Size:** `4MB (32Mb)`
- **Partition Scheme:** `Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS)`

```bash
arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc,FlashSize=4M,PartitionScheme=default firmware/MiniPiHole_ESP32C3
```

### Option C: Over-The-Air (OTA) Update
Open `http://<ESP32_IP>/update` in your browser or run:
```bash
curl -F "firmware=@MiniPiHole_ESP32C3.ino.bin" http://192.168.1.53/update
```

## USB CDC Serial Commands (`115200` baud)
- `PING` — health check
- `INFO` — prints JSON status, IP, Wi-Fi state, query stats
- `SET_WIFI <ssid>|<pass>|<ip_or_dhcp>|<gw>|<sn>|<dns>` — saves to NVS & connects
- `ADD_BLOCK <domain>` — adds a custom blocked domain to NVS
- `PAUSE` / `RESUME` — pauses blocking for 5 minutes or resumes
- `RESET_CFG` / `REBOOT` — resets NVS or reboots MCU
