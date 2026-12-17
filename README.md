# Rogue Wi-Fi/Evil Twin Detector

An automated, button-free **2.4 GHz Rogue Wi-Fi & Evil Twin Detector** built with an **ESP32 DevKit V1**, a **0.96" I2C OLED display**, status LEDs, a passive buzzer, and real-time **Telegram Bot** control (`@EvilTwinAlert_bot`).

When a rogue access point or mobile hotspot clones a trusted Wi-Fi network name (**SSID**) using a different **MAC address (BSSID)**, the ESP32 flags the mismatch within seconds—triggering an on-board OLED warning, alert LED, audible buzzer alarm, and an interactive Telegram danger notification.

> **Demo Video:** [Watch on TikTok](https://vt.tiktok.com/ZSG5pN6Ux/)

---

## Features

- **Button-Free Telegram Control:** Manage everything remotely via `/menu`, `/learn`, `/list`, `/status`, and `/clear` with fast **2-second polling** (`TG_POLL_INTERVAL_MS`).
- **Pre-Save MAC Clues:** Before saving a network, the bot inspects the BSSID and flags:
  - `⚠️RND` — Randomized / mobile hotspot MAC address
  - `(Factory)` — Hardware-assigned router MAC address
  - `⚠️DUP` — Duplicate SSID detected in the current scan
  - `⚠️OPEN` — Unencrypted open network
- **Persistent NVS Storage:** Stores up to **32 trusted access points** in ESP32 non-volatile flash (`Preferences`) with a 30-day NTP auto-reset option.
- **Multi-Modal Local Alerts:** Displays `!! EVIL TWIN? !!` with the rogue network name, signal strength (dBm), and channel on the OLED, lights the alert LED, and sounds the passive buzzer.
- **Interactive Telegram Danger Alerts:** Sends the **Fake MAC vs. Real MAC**, channel, and RSSI with one-tap response buttons (**It's mine**, **Real threat**, **Ignore**).

---

## Hardware & Wiring

### Components
- **ESP32 DevKit V1** (30-pin, CP2102 USB-UART)
- **0.96" I2C OLED Display** (SSD1306, 128×64)
- **Green Status LED** + 220 Ω resistor
- **Red / Alert LED** + 220 Ω resistor
- **Passive Buzzer**
- Breadboard & jumper wires

### Pin Mapping

| Component | Pin | ESP32 GPIO |
| :--- | :--- | :--- |
| **OLED Display** | `GND` | `GND` |
| **OLED Display** | `VDD` | `3V3` |
| **OLED Display** | `SDA` | `D21` |
| **OLED Display** | `SCK` | `D22` |
| **Green Status LED** | Anode (`+`) via 220 Ω | `D25` |
| **Alert LED** | Anode (`+`) via 220 Ω | `D26` |
| **Passive Buzzer** | Signal (`+`) | `D27` |

---

### Wiring Diagram

<img width="1600" height="900" alt="wiring_diagram" src="https://github.com/user-attachments/assets/0d2014a2-e3d3-44b2-b2e6-b4760d1a65d5" />


## Software Setup

### 1. Arduino IDE & Libraries
1. Install **Arduino IDE** and add the **ESP32 Board Package** (Espressif Systems).
2. Install the required libraries via **Sketch → Include Library → Manage Libraries**:
   - `Adafruit SSD1306`
   - `Adafruit GFX Library`
3. Place `evil_twin_detector.ino` inside a folder named `evil_twin_detector/`.

### 2. Configure Credentials
Open `evil_twin_detector_pick.ino` and replace the placeholder credentials with your own:

```cpp
const char* HOME_SSID = "YOUR_HOTSPOT_SSID";
const char* HOME_PASS = "YOUR_HOTSPOT_PASS";
const char* BOT_TOKEN = "YOUR_BOT_TOKEN";   // From @BotFather on Telegram
const char* CHAT_ID   = "YOUR_CHAT_ID";     // From @userinfobot on Telegram
const char* GEMINI_API_KEY = "YOUR_GEMINI_API_KEY"; // Optional: From Google AI Studio
```

> **Security Tip:** Never commit your real `BOT_TOKEN`, `CHAT_ID`, `GEMINI_API_KEY`, or Wi-Fi password to a public GitHub repository.

### 3. Upload & Run
1. Select **Board: ESP32 Dev Module** and your COM/USB port.
2. Click **Upload**.
3. Power the ESP32 (via USB or power bank) with your `HOME_SSID` hotspot active, then open your bot on Telegram and send `/menu`.

---

## Telegram Bot Commands

| Command | Action |
| :--- | :--- |
| `/menu` | Opens the interactive control panel |
| `/learn` | Scans nearby 2.4 GHz networks and displays MAC clues before saving |
| `/list` | Lists saved trusted APs with one-tap removal |
| `/status` | Shows uptime, saved AP count, and current monitoring state |
| `/clear` | Clears all saved trusted APs from NVS flash |

---

## How Detection Works

1. **Learn Phase:** You trigger a scan via `/menu` → **Learn (Scan Wi-Fi)**. The bot lists nearby 2.4 GHz networks along with MAC origin clues (`Factory` vs. `⚠️RND`) so you don't accidentally whitelist a spoofed hotspot.
2. **Monitoring Phase:** Every **5 seconds** (`SCAN_INTERVAL_MS`), the ESP32 scans nearby 2.4 GHz beacons and compares every detected SSID against its saved NVS list.
3. **Evil Twin Match:** If a saved SSID appears with an **unknown MAC address**, the ESP32 immediately triggers the OLED warning, lights the alert LED, beeps the buzzer, and sends a Telegram danger alert comparing the **Fake MAC** and **Real MAC**.
4. **Gemini AI Risk Analysis:** Right after the danger alert (or when you tap **⚠️ Real threat**), the ESP32 sends `⏳ Waiting for Gemini AI analysis...` and queries the Gemini API with the suspicious and legitimate MACs, channel, and RSSI to return a **Risk Level** and concise explanation.


---
## Tools and AIs Assistance

1. Arduino IDE
2. Visual Studio Code
3. Google Gemini Model Hydrogen
4. Claude Model Sonnet 5.5
---

## Disclaimer

This project is built strictly for **educational and authorized network security testing** purposes. Only monitor networks you own or have explicit permission to test.
