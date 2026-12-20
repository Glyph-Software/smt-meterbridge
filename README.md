# Smart Meter Texas MeterBridge

**Your home's electricity use, from your own Texas smart meter, on a tiny desk display and in Apple Home.**

MeterBridge is ESP-IDF firmware for the **Waveshare ESP32-C6-LCD-1.47**. It signs in to
[Smart Meter Texas](https://www.smartmetertexas.com) (SMT) with your account, requests on-demand
meter reads, and turns them into:

- a 320 × 172 colour dashboard: current power, today's energy, the meter register, yesterday's
  15-minute load profile, and the last 7 days;
- a **Matter over Wi-Fi** electrical sensor, so Apple Home (or any Matter controller) shows power
  and cumulative energy, plus an energy tariff with your price per kWh.

It needs no clamps, wiring, or electrician. The data comes from the utility meter that's already
on your house.

<p align="center">
  <img src="docs/images/now_evening.png" width="320" alt="Now page: 1.85 kW using now, 23.4 kWh today, meter at 48,213 kWh">
  <img src="docs/images/day.png" width="320" alt="Day page: yesterday's 15-minute usage bars, 32.2 kWh, peak 4.4 kW at 8:30 PM">
  <img src="docs/images/week.png" width="320" alt="Week page: daily totals for the last 7 days, 28.6 kWh per day average">
</p>

<sub>Screens rendered on the desktop from sample data by <code>tools/host_test.sh</code>; the firmware draws the same pixels.</sub>

---

## Contents

- [Features](#features)
- [How it works](#how-it-works)
- [Hardware](#hardware)
- [Quick start](#quick-start)
- [Adding it to Apple Home](#adding-it-to-apple-home)
- [Using the device](#using-the-device)
- [Firmware updates over Wi-Fi](#firmware-updates-over-wi-fi)
- [Configuration](#configuration)
- [Matter data model](#matter-data-model)
- [Project layout](#project-layout)
- [Desktop tests and screen previews](#desktop-tests-and-screen-previews)
- [Troubleshooting](#troubleshooting)
- [Security and privacy](#security-and-privacy)
- [Limitations](#limitations)
- [License](#license)

---

## Features

| | |
|---|---|
| **Live-ish power** | Average power between the last two meter reads, refreshed about every 30 minutes. |
| **Today's energy** | kWh since midnight. When two reads fall on either side of 00:00, it interpolates the register at midnight. |
| **Meter register** | The utility meter's own kWh reading and the time it was taken. |
| **Yesterday's profile** | 96 bars of 15-minute interval data with the peak demand and when it happened. |
| **7-day history** | Daily totals and the average. |
| **Apple Home / Matter** | Electrical Sensor + Electrical Meter (ActivePower, CumulativeEnergyImported) and an Electrical Energy Tariff endpoint (price per kWh). |
| **Pairing on screen** | Until it's in a home, the display shows the Matter QR code and setup code. Press **BOOT** to show it again later. |
| **Polite to SMT** | Adaptive read cadence, exponential back-off, auth-failure lockout protection, and state kept across reboots so a restart doesn't spend extra reads. |
| **Web OTA** | Password-protected update page at `http://meterbridge.local/` with automatic rollback if the new firmware can't reach Wi-Fi. |
| **Status at a glance** | Status dot: green = fresh, blue = talking to SMT, grey = last attempt failed, amber = data older than 2 h. |

## How it works

```
 ┌──────────────┐  HTTPS (CA-verified)   ┌───────────────────────┐
 │ Smart Meter  │◀──────────────────────│   ESP32-C6 MeterBridge │
 │ Texas API    │  login, on-demand read │                       │
 └──────────────┘  15-min interval data  │  smt_client ─▶ UI ─▶ LCD
                                         │       │               │
                                         │       ▼               │
                                         │  Matter server        │
                                         └───────┬───────────────┘
                                                 │ Matter over Wi-Fi
                                                 ▼
                                          Apple Home hub
```

1. **Sign in** to SMT with the username and password from `main/config/smt_secrets.h`, and find
   the meter's ESIID and meter number.
2. **Request an on-demand read** (`/api/ondemandread`), then poll `latestodrread` every 15 s for
   up to 5 minutes, the same way SMT's own web app does.
3. **Derive power** from the change in the kWh register between two reads:
   `W = ΔkWh × 3 600 000 / Δt(s)`. One read gives the register; it takes a second one for a power
   value.
4. **Fetch history**: 15-minute interval data for the last 7 days, retried until yesterday's data
   is published (usually the next morning).
5. **Publish to Matter**: ActivePower and CumulativeEnergyImported are updated on every new read,
   and subscribed controllers (Apple Home) get a report.

### Read cadence

SMT limits on-demand reads per meter (community reports put it at roughly 1–2 per hour), so the
schedule adapts:

| Situation | Next read |
|---|---|
| Normal | every **30 min** |
| SMT ignored or refused a request | every **60 min** for 6 h, then back to 30 min |
| Network or server error | back-off 1 → 5 → 15 → 60 min |
| Login rejected (wrong password) | after **6 h**, so the account doesn't get locked |
| Login answered 403 (rate limit) | after **60 min** |

All of these are in [`main/config/app_config.h`](main/config/app_config.h).

## Hardware

| Part | Notes |
|---|---|
| [Waveshare ESP32-C6-LCD-1.47](https://www.waveshare.com/wiki/ESP32-C6-LCD-1.47) | ESP32-C6 (Wi-Fi 6, BLE 5), 8 MB flash, 1.47" ST7789 172 × 320 IPS LCD, used in landscape |
| USB-C cable + 5 V supply | Any phone charger works |
| A Smart Meter Texas account | Free at smartmetertexas.com, for homes on the Oncor, CenterPoint, AEP Texas and TNMP networks |
| A Matter controller (optional) | An Apple Home hub (HomePod or Apple TV) for remote access and background updates |

Pin assignments, panel offsets and orientation (with the evidence behind each value) are in
[`main/config/boards/ws_c6_lcd_147.h`](main/config/boards/ws_c6_lcd_147.h). The onboard RGB LED is
kept off.

## Quick start

### 1. Install ESP-IDF

ESP-IDF **v5.5.x** (v5.4 or newer is required). The default install location `~/esp/esp-idf` is
assumed below.

```sh
. ~/esp/esp-idf/export.sh
```

`esp-matter ~1.6` and the QR code library are downloaded by the IDF Component Manager on the
first build (see [`main/idf_component.yml`](main/idf_component.yml)).

### 2. Add your secrets

```sh
cp main/config/smt_secrets.h.example  main/config/smt_secrets.h    # required: SMT login
cp main/config/ota_secrets.h.example  main/config/ota_secrets.h    # optional: web OTA password
cp main/config/wifi_secrets.h.example main/config/wifi_secrets.h   # optional: development Wi-Fi
```

| File | Purpose |
|---|---|
| `smt_secrets.h` | `SMT_USERNAME`, `SMT_PASSWORD`, and optionally `SMT_ESIID` if the account has several meters. Without it, the display shows **SMT LOGIN NEEDED**. |
| `ota_secrets.h` | `OTA_PASSWORD` (8+ characters) for the update page. Without it, web OTA is off. |
| `wifi_secrets.h` | Lets an **unpaired** device join this 2.4 GHz network on its own. You don't normally need it: Apple Home sends your Wi-Fi during pairing. |

All three are git-ignored, and the build detects them automatically.

### 3. Build and flash

```sh
idf.py set-target esp32c6     # first time only
idf.py build
idf.py -p /dev/cu.usbmodem* flash monitor
```

The first flash has to be over USB: it installs the bootloader with rollback support and the
custom partition table (two 3 MB app slots for OTA).

### 4. (Optional) Check your SMT login from the computer

```sh
python3 -I tools/smt_probe.py          # login, meter list, latest read, interval data
python3 -I tools/smt_probe.py --odr    # also requests a fresh on-demand read (uses SMT's quota)
```

The probe makes the same calls as the firmware, using only the Python standard library. It saves
redacted responses to `tools/fixtures/live/` (git-ignored) for the desktop tests.

## Adding it to Apple Home

1. Power the device. Until it's in a home, the screen shows **ADD TO APPLE HOME** with a QR code
   and an 11-digit setup code.
2. On your iPhone, open **Home → + → Add Accessory** and scan the code.
3. iOS warns that this is an **uncertified accessory**. That's expected for a DIY device using
   Matter test vendor/product IDs. Choose **Add Anyway**.
4. The Home app sends your Wi-Fi network over Bluetooth, and the device joins it. Bluetooth is
   then turned off to free memory.

Once it's added, the normal pages start rotating. To add it to a second home or another Matter app,
press **BOOT**: the QR code is shown again for 2 minutes and a pairing window opens over Wi-Fi.

If the device is removed from its last home, it restarts and goes back to pairing mode by itself.

## Using the device

The pages rotate automatically (pages without data are skipped):

| Page | Shows | Time on screen |
|---|---|---|
| **Now** | Power (W or kW) with a load bar, today's kWh, meter register, next read time | 12 s |
| **Day** | Yesterday's 15-minute bars, total kWh, peak power and time | 9 s |
| **Week** | Daily totals for the last 7 days and the average | 9 s |
| **Pair** | Matter QR code and setup code | while unpaired / after BOOT |

**BOOT button:** press once to show the pairing QR code for 2 minutes. Press again to go back.

<p align="center">
  <img src="docs/images/now_first_read.png" width="300" alt="Requesting a meter read">
  <img src="docs/images/now_heavy_stale.png" width="300" alt="Stale data warning in amber">
</p>

When there's no power value yet, the big number is replaced with what the device is doing
(**SIGNING IN TO SMT**, **REQUESTING A METER READ**, **WAITING FOR A SECOND READ**, …). The bottom
line shows the next read time or the latest problem (**SMT LIMITING READS**, **STALE – LAST READ
3 H AGO**, …).

## Firmware updates over Wi-Fi

With `ota_secrets.h` in place:

1. `idf.py build`
2. Open **http://meterbridge.local/** (or `http://<device-ip>/`, which is printed in the serial log)
   and sign in as user `ota` with your `OTA_PASSWORD`.
3. Choose `build/smart_meter_display.bin` and select **Upload & install**. The display shows the
   progress.

<p align="center"><img src="docs/images/ota_progress.png" width="300" alt="Updating firmware 47%"></p>

Safeguards:

- The image must be an ESP32-C6 app with the same project name and the same board ID, or it's
  rejected before anything is written.
- It's written to the inactive slot while the current firmware keeps running, and the SHA-256 is
  checked.
- After the reboot, the new firmware has **5 minutes** to reach Wi-Fi with the update server
  running. Otherwise the bootloader rolls back to the previous version.

> The internal CMake project name stays `smart_meter_display` (hence the `.bin` name). Web OTA
> only accepts images with the same project name, so renaming it would need one USB flash.

Bump `PROJECT_VER` in the top-level [`CMakeLists.txt`](CMakeLists.txt) for each release, so the
version on the update page and in the boot log tells builds apart.

## Configuration

Everything that isn't a secret is in [`main/config/app_config.h`](main/config/app_config.h):

| Setting | Default | Meaning |
|---|---|---|
| `SMT_READ_FAST_S` / `SMT_READ_SLOW_S` | 30 min / 60 min | Read cadence (see [Read cadence](#read-cadence)) |
| `SMT_SLOW_HOLD_S` | 6 h | How long to stay on the slow pace |
| `SMT_ODR_POLL_S` × `SMT_ODR_POLLS` | 15 s × 20 | Polling for an on-demand read result |
| `SMT_STALE_AFTER_S` | 2 h | Data age that turns the status amber |
| `UI_PAGE_*_S` | 12 / 9 / 9 / 15 s | Time on screen for each page |
| `UI_POWER_FULL_SCALE_W` | 6000 W | Power at a full load bar |
| `TIME_POSIX_TZ` | `CST6CDT,M3.2.0,M11.1.0` | Time zone (SMT reports Central time) |
| `TARIFF_PRICE_PER_KWH` / `TARIFF_DECIMALS` | 135673 / 6 | All-in price ($0.135673/kWh) published over Matter; `0` = unknown |
| `MATTER_TEST_POWER_W` | 0 | Report a fixed wattage over Matter, for testing what Home shows |
| `MATTER_NODE_LABEL` | `MeterBridge` | Default accessory name in some controllers |
| `MDNS_HOSTNAME` | `meterbridge` | `http://<name>.local/` for web OTA |
| `OTA_CONFIRM_TIMEOUT_S` | 300 s | Rollback deadline for new firmware |

Manufacturer and model strings (shown under the accessory's details in Apple Home) are in
[`main/config/CHIPProjectConfig.h`](main/config/CHIPProjectConfig.h).

### Setting your price

SMT doesn't provide prices. Add the per-kWh parts of your bill or Electricity Facts Label
(retail energy charge + TDSP delivery charge) and write the total with 6 decimals. For example,
6.70 ¢ + 6.8673 ¢ = $0.135673 → `135673`. Fixed monthly charges can't be expressed in Matter's
`CurrentPrice`, so leave them out.

## Matter data model

| Endpoint | Device types | Clusters | Values |
|---|---|---|---|
| 0 | Root Node | Basic Information, … | Vendor "Glyph Software LLP", product "Smart Meter Texas MeterBridge" |
| 1 | Electrical Sensor (0x0510) + Electrical Meter (0x0514) | Power Topology (node), Electrical Power Measurement (AC), Electrical Energy Measurement (imported, cumulative) | `ActivePower` in mW (null until two reads), `CumulativeEnergyImported` in mWh = the meter register, so it never goes backwards |
| 2 | Electrical Energy Tariff (0x0513) | Commodity Price | `CurrentPrice` per kWh in USD, published once the clock is set |

Power accuracy is reported as *calculated, not measured, ±5 %*, since it's an average from two
register reads. Energy is reported as *measured*, because it's the utility's revenue meter.

## Project layout

```
.
├── CMakeLists.txt            project, version
├── sdkconfig.defaults        ESP32-C6, Matter, BLE, mbedTLS CA bundle, rollback
├── partitions.csv            nvs, otadata, 2 × 3 MB app slots, factory NVS
├── main/
│   ├── app_main.cpp          boot, UI loop, page rotation, BOOT button
│   ├── config/               app_config.h, board pins, CHIP config, *_secrets.h(.example)
│   ├── smt/                  Smart Meter Texas client, JSON parsing, read schedule + meter logic
│   ├── matter/               Matter endpoints, delegates, pairing window, value publishing
│   ├── display/              ST7789 driver, banded renderer, fonts
│   ├── ui/                   page rendering (pure C, no ESP-IDF: also builds on the desktop)
│   ├── net/                  Wi-Fi/SNTP helpers, small mDNS responder for meterbridge.local
│   ├── ota/                  password-protected web OTA with rollback
│   └── led/                  onboard RGB LED (kept off)
├── tools/
│   ├── smt_probe.py          SMT API probe (standard library only)
│   ├── host_test.sh          desktop tests + screen previews
│   └── host_render.c         the tests themselves
└── docs/images/              screen previews used in this README
```

The ESP32-C6 has to fit Matter, Wi-Fi, BLE and TLS into its RAM, so the screen is rendered in
four 43-row bands (27.5 KB) instead of a full 110 KB frame, with a 16 KB cache of rasterised text.
The LCD is only redrawn when something visible changes.

## Desktop tests and screen previews

```sh
tools/host_test.sh
```

This compiles the parser, meter logic, renderer and mDNS packet code with the system C compiler
and runs the tests: SMT response parsing (including any real responses saved by
`smt_probe.py`), the power and midnight/DST maths, the read scheduler, history merging,
banded vs full-frame rendering, and mDNS packets. It writes every screen to
`build-host/frames/*.png` and a contact sheet to `build-host/contact_sheet.png`.

It needs `IDF_PATH` (for cJSON). Run `idf.py build` once first so the QR code library has been
downloaded.

## Troubleshooting

| Symptom | What to check |
|---|---|
| **SMT LOGIN NEEDED** | `main/config/smt_secrets.h` is missing or still has the template values. Rebuild after creating it. |
| **SMT LOGIN REJECTED** | Wrong username or password. The device waits 6 h before trying again. Check them with `tools/smt_probe.py`. |
| **SMT LIMITING READS** | SMT ignored the on-demand request. The device slows to one read an hour for 6 h. This is normal from time to time. |
| **WAITING FOR A SECOND READ** | Power needs two reads; the second arrives at the next scheduled read. |
| Day/Week pages missing | SMT publishes interval data the next day. The device retries every 3 h (every 30 min while there's no history at all). |
| Apple Home shows an older power value than the display | Make sure you're on firmware with the data-version fix in `matter_meter.cpp`. Home updates when the device reports a new read (every 30–60 min). Check that a Home hub is online. |
| Device stays on the QR code after pairing | Pairing didn't finish. Remove the accessory from Home if it's listed there and scan again. |
| `meterbridge.local` doesn't resolve | Use the IP address from the serial log or your router. Some networks block mDNS between Wi-Fi and wired clients. |
| Update rejected: *different project* | The `.bin` isn't from this project, or the CMake project name was changed (flash once over USB). |

Serial log: `idf.py -p /dev/cu.usbmodem* monitor`. The device also logs free heap every 10 minutes.

## Security and privacy

- **Credentials** live only in git-ignored headers and are compiled into the firmware. They're never
  logged. Don't share `.bin` files from a configured build.
- **TLS** to smartmetertexas.com is verified against ESP-IDF's CA bundle. Insecure mode is never
  used.
- **Web OTA** uses HTTP Basic auth over plain HTTP on your LAN. Use it on a trusted network.
- **Your data stays local**: the device only talks to SMT, NTP, and your Matter controllers.
  There's no cloud service of its own.
- `tools/smt_probe.py` replaces the token, address, ESIID and meter number with placeholders before
  saving responses, and never prints or saves the password.

## Limitations

- **Not real time.** SMT on-demand reads are rate limited, so power is a 30–60 minute average,
  not an instantaneous reading.
- **Texas only.** It needs a Smart Meter Texas account (ERCOT competitive areas served by Oncor,
  CenterPoint, AEP Texas or TNMP).
- **Unofficial API.** It uses the same endpoints as SMT's web app, which may change without notice.
- **Uncertified Matter device.** It uses test vendor/product IDs, so iOS shows an "uncertified
  accessory" prompt when pairing.
- **Import only.** Solar export isn't reported.

## License

Copyright 2026 Glyph Software LLP. Licensed under the [Apache License, Version 2.0](LICENSE).
See [NOTICE](NOTICE) for attributions.

---

<sub>Smart Meter Texas is a service of the Texas transmission and distribution utilities. This
project isn't affiliated with or endorsed by Smart Meter Texas, Waveshare, Apple, or the
Connectivity Standards Alliance.</sub>
