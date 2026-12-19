# HOMEsmthng

New to the project? Start with the
[beginner-friendly setup guide](https://modsmthng.github.io/homesmthng/guide/).

HOMEsmthng turns supported ESP32-S3 display boards into a HomeKit smart switch dashboard powered by HomeSpan and LVGL.

The project is built for VS Code with PlatformIO using `pioarduino`, with one shared codebase for multiple round display boards.

Demo video: https://youtu.be/96I17sV4fLk?si=4SN58w6wTHuDt7Tn

## Highlights

- Shared LVGL UI across all supported boards
- HomeKit bridge based on HomeSpan
- Support for 9 switch endpoints
- Board-specific display and touch backends selected at build time
- Shared `466x466` UI canvas across targets
- Display care features such as pixel shift, configurable standby (off, dim, or clock), and timezone selection
- Optional weather and Home Assistant sensor readouts on both the Clock Button screen and standby Clock Saver (up to 3 entities, simultaneous display with weather, and an optional outer 0–100% progress ring)

## Supported Boards

- `trgb_full_circle`: LilyGo T-RGB 2.1" Full Circle
- `lilygo_amoled_175`: LilyGo T-Display-S3 AMOLED 1.75"
- `waveshare_amoled_175`: Waveshare ESP32-S3 Touch AMOLED 1.75"

- 3D-Prints: [Housings](https://www.printables.com/@dubios42/collections/2861668)

The UI is normalized to a shared `466x466` canvas. On the T-RGB this leaves a `7px` black border around the active UI area.

## Toolchain

- IDE: VS Code with the PlatformIO extension
- Platform: `https://github.com/pioarduino/platform-espressif32/releases/download/55.03.37/platform-espressif32.zip` (Arduino-ESP32 `3.3.7` / ESP-IDF `5.5`, pinned for HomeSpan 2.1.x compatibility)
- Framework: Arduino

## Quick Start

1. Open the repository in VS Code with PlatformIO installed.
2. Pick one of the supported environments from `platformio.ini`.
3. Build and upload the firmware.
4. On first boot, join the temporary Wi-Fi access point `HOMEsmthng` if credentials are not stored yet.
5. Add the accessory in Apple's Home app using the pairing code shown on the device.

## Build

Build from the repository root with one of these environments:

```bash
pio run -e trgb_full_circle
pio run -e lilygo_amoled_175
pio run -e waveshare_amoled_175
```

Upload firmware:

```bash
pio run -e trgb_full_circle -t upload
pio run -e lilygo_amoled_175 -t upload
pio run -e waveshare_amoled_175 -t upload
```

Open the serial monitor:

```bash
pio device monitor -b 115200
```

## Browser Installer

The latest published release can be installed from
[modsmthng.github.io/homesmthng](https://modsmthng.github.io/homesmthng/) using
desktop Chrome or Edge and a USB data cable.

- **Update** keeps Wi-Fi credentials, HomeKit pairing, Home Assistant configuration, and display settings.
- **Install / Reinstall** erases the complete flash before installing HOMEsmthng.

The display model must be selected manually because all supported boards use an
ESP32-S3 and cannot be distinguished reliably by the browser flasher.

The browser installer is built and deployed automatically when a GitHub Release
is published. Before publishing the first release, configure **Settings → Pages →
Source** to use **GitHub Actions**. Pull requests and pushes to `main` validate
all firmware targets, the installer build, its manifest, and firmware checksums
without deploying the site.

Legal and privacy pages are intentionally not stored in this public repository.

## Home Assistant Clock Sensors

Both the **Clock Button** screen and the standby **Clock Saver** can display up to three live Home Assistant sensors simultaneously alongside the weather monogram — for example, solar/PV power, house/grid feed-in, and battery state of charge (SOC).

### Setup

1. In Home Assistant, open **Profile → Security → Long-Lived Access Tokens** and create a token for HOMEsmthng.
2. Open the device's local Admin Web UI (Port `8080`, URL shown on the **Settings** screen) and expand **Home Assistant**.
3. Enable **Home Assistant on clock views** and select whether to show values on the **Clock Button screen**, the **standby Clock Saver**, or both.
4. Enter your **Home Assistant URL** (for example `http://homeassistant.local:8123` or your local IP), paste the **Long-Lived Access Token**, and choose a refresh interval (`5–3600` seconds, default `15`).
5. Configure up to 3 sensor slots with their Home Assistant **Entity ID**, an **Icon** (`Sun / Solar`, `Bolt / Power`, `Home / Grid`, `Battery / SOC`, `Arrow / Feed-in`, `Power`, or `None`), and an optional **Unit override** (defaults to Home Assistant's `unit_of_measurement`):
   - **Slot 1 & Slot 2:** shown side by side on the first row (e.g. solar power and grid feed-in).
   - **Slot 3:** shown on the second row, with an optional toggle **Show Slot 3 as outer progress ring (0–100%)** for percentage sensors such as battery SOC.
6. Click **Save & test connection** to verify the live values immediately.

### How It Works

- All configured entities and units are fetched in a single `POST /api/template` request (HTTP or HTTPS) from a background FreeRTOS task on Core 0, keeping touch input and clock hand updates smooth on Core 1.
- When both Weather and Home Assistant are active, Weather sits in the upper half of the dial and Home Assistant values sit in the lower half; when only one is active, it dynamically avoids the hour hand.
- Configuration and credentials are stored in a dedicated NVS namespace (`ha_cfg`) and preserved across firmware updates.

## Project Layout

- `platformio.ini`: shared build configuration and the three supported board environments
- `src/main.cpp`: high-level firmware orchestration and the HomeSpan/LVGL callback graph
- `src/core/`: shared application state, settings persistence, utilities, and board profiles
- `src/display/`: LVGL UI setup, shared `ClockFaceUi` clock/complication renderer, standby behavior, and board-specific display and touch backends
- `src/hardware/`: hardware services such as battery and charging telemetry
- `src/services/`: weather handling, Home Assistant REST polling (`home_assistant.cpp`), provisioning, and the local web administration UI
- `include/`: public headers for the firmware modules plus the LVGL configuration
- `boards/`: local PlatformIO board definitions
- `web-flasher/`: static browser installer, firmware manifest validation, and automated tests
- `scripts/`: PlatformIO build helpers and browser-flasher release asset generation
- `.github/workflows/`: CI builds and GitHub Pages deployment for published firmware releases

## Board Notes

### LilyGo T-RGB Full Circle

- Uses the official `LilyGo-T-RGB` backend (`LilyGo_RGBPanel` + `LV_Helper`)
- Keeps display and touch handling inside the vendor library path

### LilyGo AMOLED 1.75

- Implemented against LilyGo's official 1.75" reference hardware
- Uses the `CO5300 + CST9217` path in the current firmware

### Waveshare AMOLED 1.75

- Implemented from Waveshare's official pinout and controller data
- Uses `CO5300` display plus `CST9217` touch

## Dependencies

Firmware dependencies are resolved automatically by PlatformIO from `platformio.ini`.
The pinned Python helper used by the build is listed in `requirements-build.txt`.
If it is missing from PlatformIO's Python environment, the build prints the
exact installation command for that environment.

Main libraries:

- HomeSpan
- lvgl 8.x
- LilyGo T-RGB library for the T-RGB target
- GFX Library for Arduino for AMOLED targets
- SensorLib for AMOLED touch handling

## License

This project is released under the **Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (CC BY-NC-SA 4.0)** license.

- You may share and adapt the code.
- You must give appropriate credit.
- Commercial use is not permitted.
- Derivative work must use the same license.

Full license text: <https://creativecommons.org/licenses/by-nc-sa/4.0/>
