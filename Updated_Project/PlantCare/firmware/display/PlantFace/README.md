# PlantFace

An animated potted plant with a face, for the **Waveshare ESP32-S3-Touch-AMOLED-1.8**. It is the display of Team 3's
Plant Care Companion (checklist steps 23, 24 and 29): it subscribes to the plant's condition reports on **AWS IoT
Core** and shows them as a face. There is one look for each condition, so you can tell at a glance whether the plant is
happy, thirsty, too wet, in low light, too hot, too cold, being watered, out of reservoir water, or offline. Holding the
screen opens a card with the full report.

```
XIAO sensors -> AWS IoT Core -> condition analysis -> AWS IoT Core --(MQTT/TLS, topic plantcare/team3/pothos1/condition)--> PlantFace
```

## Controls

| Input | Action |
|---|---|
| Hold the screen (> 350 ms) | Report details card; release to close |
| **BOOT** or **PWR**, short press | Pin the details card open / closed |
| Tap the plant | It winks and chirps (or closes a pinned card) |
| Tap the top bar, or hold **BOOT** 1 s | Settings menu |
| Tilt the board | The eyes follow the tilt |

**Settings menu:**
- **Battery card:** percentage, voltage, and charging / USB / battery state.
- **Brightness slider:** minimum 5%, so the screen never goes fully black.
- **Volume slider:** 0% mutes.
- **Network lines:** the Wi-Fi network and IP address, and the topic.
- **WI-FI SETUP** and **BACK** buttons.

Brightness and volume are saved in flash (NVS namespace `plantface`, keys `bri` and `vol`) and survive reboots.

## First start: Wi-Fi setup

With no network saved, or after **WI-FI SETUP** in the settings, the display opens its own hotspot and shows a QR
code:

1. Scan the QR code with a phone camera, or join the hotspot `PlantFace-XXXX` with the password on the screen.
2. The setup page opens by itself. If it doesn't, browse to `http://192.168.4.1`.
3. Pick the network and enter its password. For WPA2-Enterprise networks such as eduroam, also enter the username.
   You can change the state topic here too.
4. **Save and connect.** The display restarts and connects.

The network is stored in the display's flash, not in the source code. BOOT or PWR cancels the setup and goes back to
the saved network.

## Report format

The display subscribes (QoS 1) to the condition topic. Team 3's topics:

| Topic | Purpose |
|---|---|
| `plantcare/team3/pothos1/condition` | Real plant condition and mood. **The display's default** |
| `plantcare/team3/pothos1/telemetry` | Real sensor readings (not used by the display) |
| `plantcare/team3/sim/pothos1/condition` | Simulated conditions for testing. **The display's AWS policy does not allow it yet**: AWS drops the connection on subscribe |
| `plantcare/team3/sim/pothos1/telemetry` | Simulated sensor readings |

The backend publishes a full report about every 2 s, for example:

```json
{
  "schema": 1, "mode": "live", "profile": "normal",
  "ts": "2026-11-20T19:28:22.285Z", "report_seq": 29400,
  "sample_ts": "2026-11-20T16:45:54.821Z",
  "source": { "device_id": "sensor-01", "boot_id": "boot-7d40caa5c1748d3b", "seq": 721 },
  "freshness_timeout_s": 180,
  "watering": { "stage": "DISARMED", "fault": null, "pump_on": false, "command_id": null, "cooldown_remaining_s": 0 },
  "data_status": "stale", "invalid_fields": ["soil"],
  "state": "unknown", "mood": "regular", "issues": [], "details": [],
  "reason": "Measurements stale"
}
```

| Field | Used for |
|---|---|
| `state` | The primary condition; it picks the face (table below). Any case; spaces and dashes count as `_` |
| `data_status` | `stale` shows the "Data stale" face (asleep) and `invalid` the invalid-reading face, whatever the state |
| `watering.pump_on` | `true` shows the watering face, whatever the state |
| `mood` | `happy`, `regular` (or `ok`), `sad`. If missing: happy for happy and watering, okay for offline/invalid/unknown/stale, else okay with one issue and sad with two or more |
| `issues` | Active issues; with `invalid_fields`, the first 3 are listed on the card. If `state` is not a known condition, the first known issue picks the face |
| `invalid_fields` | Listed on the card as "Invalid: soil" |
| `reason` | Free text, word-wrapped on the card (up to 119 characters) |
| `ts` | When the report was published. The display uses the age of `sample_ts` (or `ts` if absent) and `freshness_timeout_s` to detect stale data. |
| `sample_ts` | When the sensors were read; shown on the card as "Measured …" and "x ago" |
| `mode` | Anything other than `live` is noted in the card footer (e.g. "· sim") |
| `valid` | `false` shows the invalid-reading face |

Timestamps can be ISO 8601 with `Z` or an offset (without one, US Eastern time is assumed), or Unix seconds or
milliseconds. The other fields (`schema`, `profile`, `report_seq`, `source`, `details`, the rest of `watering`) are
ignored for now. Every 30 s the serial log prints one raw message, to check the format.

Only a change of condition, mood or issues counts as news (sound, eyes widening). The backend repeats the same
condition every 2 s, and the face does not react to each repeat.

### Faces

| Condition | `state` names accepted | Look |
|---|---|---|
| Happy | `happy`, `thriving`, `healthy`, `ok`, `good` | Big smile, blush, raised leaves and a bud |
| Thirsty | `thirsty`, `dry`, `needs_water`, `low_moisture` | Pale cracked soil, wilted leaves, tongue out; drop in the thought bubble |
| Too wet | `too_wet`, `overwatered`, `wet`, `soggy` | Dark glossy soil, a puddle around the pot, queasy wobbly mouth |
| Low light | `low_light`, `too_dark`, `dark` | Dimmed scene, heavy eyelids; moon in the bubble |
| Too hot | `too_hot`, `hot` | Warm red tint, flushed, panting, sweat drops; thermometer in the bubble |
| Too cold | `too_cold`, `cold` | Blue tint, shivering, chattering mouth; snowflake in the bubble |
| Watering | `watering`, `watering_now` | Delighted, looking up at a watering can that pours drops into the pot |
| Reservoir empty | `reservoir_empty`, `check_reservoir`, `check_water_reservoir`, `low_reservoir` | Worried brows, frown; empty tank in the bubble |
| Sensor offline | `offline`, `sensor_offline`, `device_offline`, `no_data` | Asleep and dimmed, floating "z" |
| Invalid reading | `invalid`, `invalid_reading`, `sensor_error`, `sensor_fault`, or `data_status: invalid` | Grayish, confused; "?" in the bubble |
| Unknown | `unknown`, `undetermined` | Same as invalid, gray "?" |
| Data stale | `stale`, or `data_status: stale` | Asleep and dimmed, floating "z" (like sensor offline) |

On top of the condition, the mood sets the base expression and the plant's health (sad adds tears). `low_humidity`
and `too_much_light` are also recognized, but only as issues on the card.

## Connection states

The display's own connection overrides the condition look, so an old face is never mistaken for a live one.

| State | Status bar | Look |
|---|---|---|
| Online | green dot, "Online" | the condition's face |
| Connecting to Wi-Fi / AWS | amber pulsing dot | washed out, calmer face, eyes scan left and right, "…" bubble |
| No Wi-Fi / AWS unreachable (after 20 s) | red dot | mostly gray, worried, wobbly mouth, eyes look up, "?" bubble |
| AWS refused the topic | red dot | as above. AWS closed the connection right after the subscribe, twice: the certificate's policy does not allow that topic |
| Stale | gray-blue dot, "Last report 42 min ago" | dimmed, asleep, floating "z". No report for 30 min (`STALE_MIN`), or none at all 1 min after subscribing ("No report on the topic yet") |

How staleness is measured: once the clock is set over NTP, the age comes from the report's `ts`. Until then, it is
the time since the report arrived. A `ts` more than 5 minutes in the future means the sender's clock is wrong, so
arrival time is used instead.

## AWS IoT credentials

The display connects as the AWS IoT thing `team3-display` with its own certificate. The endpoint, client ID,
certificate, private key and Amazon root CA are compiled in from `aws_secrets.h`, which is generated from the
files AWS gave us:

```bash
tools/gen_secrets.sh ~/forDisplay > aws_secrets.h
```

`aws_secrets.h` contains the **private key**. It is in `.gitignore` and must never be committed. Anyone who
rebuilds the firmware needs their own copy of the files.

The certificate's IoT policy must allow `iot:Connect` as `team3-display`, plus `iot:Subscribe` on
`topicfilter/<topic>` and `iot:Receive` on `topic/<topic>` for the configured topic. The display never publishes.
Verified on 2026-11-20: `plantcare/team3/pothos1/condition` is allowed. `plantcare/team3/sim/pothos1/condition` and
`plants/pothos01/state` are refused.

## Testing without the cloud

The serial port (115200 baud) accepts commands. `./serial.sh` in the folder above sends commands and logs the
replies, e.g. `./serial.sh 10 demo demo status`.

| Command | Effect |
|---|---|
| `demo` | Shows the next built-in sample (one per condition, plus one with several issues). The face stays "online" in demo mode until the next restart |
| `msg <json>` | Shows a report as if it came from AWS; the card footer marks it "test report" |
| `status` | Prints the network, topic, AWS connection, clock and free memory |
| `wifi <ssid> <password>` | Saves a network and restarts. Quote an SSID that has spaces |
| `wifi-ent <ssid> <user> <password>` | Saves a WPA2-Enterprise network and restarts |
| `topic <topic>` | Saves the state topic and restarts |
| `setup` | Opens the Wi-Fi setup hotspot |
| `forget` | Erases the saved network and restarts |

To test the whole chain, publish a retained message to the topic from the AWS IoT console's MQTT test client.

## Hardware

| Part | Chip | Connection |
|---|---|---|
| Display 368×448 AMOLED | CO5300 (V2) or SH8601 (original) | QSPI: data 4/5/6/7, SCLK 11, CS 12 |
| Touch | CST820 at 0x15 (V2) or FT3168 at 0x38 (original) | I2C SDA 15, SCL 14, INT 21 |
| IO expander (display/touch reset) | TCA9554 at 0x20 | I2C |
| Accelerometer | QMI8658 | I2C |
| Power, battery, PWR key | AXP2101 at 0x34 | I2C |
| Audio | ES8311 codec + amplifier | I2S MCK 16, BCK 9, WS 45, DO 8, DI 10; amp enable GPIO 46 |
| BOOT button | — | GPIO 0 |

ESP32-S3 with 16 MB flash and 8 MB PSRAM. The board version is detected at boot by probing the touch chip's I2C
address. Only the **V2** board has been tested.

## Libraries

| Library | Version | Used for |
|---|---|---|
| ESP32 Arduino core (`esp32:esp32`) | 3.3.12 | Base platform; `ESP_I2S` (audio), `Preferences` (settings), `Wire`, FreeRTOS |
| GFX Library for Arduino (Arduino_GFX) | 1.6.4 | QSPI bus, CO5300 / SH8601 panel drivers, brightness, the full-screen canvas used by the menu |
| Arduino_DriveBus | 1.0.1 | CST820 / FT3168 touch drivers |
| Adafruit_XCA9554 (+ Adafruit_BusIO 1.17.4) | 1.0.0 | IO expander that resets the display and touch |
| SensorLib | 0.3.3 | QMI8658 accelerometer |
| XPowersLib | 0.2.6 | AXP2101: battery, charging, USB, PWR key interrupt |
| ArduinoJson | 7.4.3 | Parsing the plant reports |
| esp-mqtt, WebServer, DNSServer, espressif__qrcode (all in the ESP32 core) | 3.3.12 | MQTT over TLS, Wi-Fi setup page and its QR code |
| ES8311 driver (`es8311.c/h`, copied into the sketch) | — | Audio codec setup and volume |

All but ArduinoJson come from Waveshare's examples package (`examples/arduino/libraries`). ArduinoJson is installed
with `arduino-cli lib install ArduinoJson`.

## Build and flash

From `firmware/display`, pass the Waveshare examples' library directory to build. Add your display's port only to upload.

```bash
bash build.sh /path/to/examples/arduino/libraries
bash build.sh /path/to/examples/arduino/libraries /dev/ttyACM0
```

In Arduino IDE, open `PlantFace/PlantFace.ino` with the same libraries installed. Use the board configuration below and select the AMOLED's port. This sketch runs on the separate display board.

```
esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,CDCOnBoot=cdc,PartitionScheme=app3M_fat9M_16MB
```

Uploading needs access to the serial port. Add your user to the `dialout` group once
(`sudo usermod -aG dialout $USER`, then log out and back in). On Windows, select the display’s COM port.

Every 2 s the serial log prints a line with:
- fps and the worst frame time
- mood, condition and connection
- card position and tilt
- battery, brightness and volume
- Wi-Fi, AWS connection state, last TLS error, clock and free memory

## Approach

### Files

| File | Contents |
|---|---|
| `PlantFace.ino` | Display, input and face: pins, hardware, sound, drawing, text, power, report parsing and conditions, look, scene, overlay, status bar and card, touch, settings menu, face loop, setup/loop |
| `Network.ino` | Wi-Fi, AWS IoT MQTT client, clock (NTP), staleness and connection state, the Wi-Fi setup hotspot and page, serial commands |
| `plant_types.h` | Enums and structs used in function signatures. They must live in a header because the Arduino build inserts function prototypes above the sketch's own type definitions |
| `aws_secrets.h` | Generated credentials (not in git) |
| `fonts.h` | Generated bitmap fonts (do not edit) |
| `tools/gen_secrets.sh` | Generates `aws_secrets.h` |
| `tools/genfonts.py` | Generates `fonts.h` from the Ubuntu TTF fonts with Pillow: `python3 tools/genfonts.py fonts.h` |
| `es8311.c`, `es8311.h`, `es8311_reg.h` | ES8311 codec driver |

### Networking

The MQTT client is ESP-IDF's **esp-mqtt**, which is built into the ESP32 Arduino core, so there is no extra library.
It runs in its own FreeRTOS task: the TLS handshake (about a second with a 2048-bit key), keep-alive and reconnects
(every 5 s) never block the animation. The event handler copies each message into a one-slot mailbox; the main loop
picks it up and calls `onPlantMessage()`. Only the newest message matters, because the state topic always carries
the full current condition.

Wi-Fi reconnects on its own, and the connection is restarted if it stays down for 30 s. `netLoop()` turns Wi-Fi,
MQTT and report age into the connection state every loop. The setup hotspot uses the core's `WebServer` and
`DNSServer` (every address leads to the form, so phones show it as a sign-in page), and the QR code comes from the
core's `espressif__qrcode` component.

### Everything is a blend of "knobs"

The whole scene is described by one `Look` struct: smile, mouth open, wobble, droop, brows, blush, sleep, plant
health, stem angle, leaf spread and length, flower bud, gray (wash-out) and dim. Each mood has a target `Look`
(`MOOD_LOOK`), and `targetLook()` modifies it for the connection state. Every frame each knob moves a little
toward its target (`k = 1 - e^(-5·dt)`), so mood and connection changes always animate smoothly, even when they
change mid-transition.

On top of that, independent animations run continuously: plant sway, idle glances, blinks, winks, the tear when
sad, the overlay bubble or "z"s, and the gaze following the tilt.

### Rendering

Pushing pixels to the display is the bottleneck: about 9 MB/s even with the QSPI bus at 80 MHz, so a full
368×448 frame takes over 30 ms just to send. The renderer is built around sending as little as possible:

- **Custom drawing primitives** (spans, antialiased ellipses and rounded rectangles, triangles, thick lines, text)
  that draw into a `Target` buffer and clip to the rows it holds.
- **Band rendering:** the face screen is drawn 40 rows at a time into a small buffer in fast internal RAM, which is
  then sent to the panel with DMA. The full-screen PSRAM canvas is only used by the settings menu.
- **Dirty rectangles:** each frame only redraws what moved: the plant area (it always sways), the face area when
  the eyes or mouth change, the bubble area when offline. A full redraw happens only on mood or color changes and
  while the card slides in or out. When only some columns changed, they are packed together before sending.
- **Card occlusion:** bands fully covered by the details card skip drawing the scene underneath.
- **Fonts:** 4-bit antialiased bitmaps with a small UTF-8 decoder (supports `°` and `·`).

Result: about 33 fps idle and about 20 fps during mood transitions, capped at 40 fps.

### Sound

Short sounds are synthesized (sine or square sweeps with an envelope) in a FreeRTOS task on core 0, fed through a
queue, so writing audio never stalls the animation on core 1.

### Input

Touch is sampled once per loop and turned into down / tap / up events. The PWR button is not a GPIO: it is read by
polling the AXP2101's short-press interrupt flag every 60 ms. The BOOT button distinguishes a short press (released
within 800 ms) from a 1 s hold.

## What is done and what is not

### Verified on the device (2026-11-20)
- All condition faces, stepped through with `demo`. Most run at 34–39 fps; the ones with a constant wobble or shiver
  run at about 18 fps
- Wi-Fi setup page (hotspot, QR code, network scan) and saving a network
- MQTT over TLS to AWS IoT Core on `plantcare/team3/pothos1/condition`: subscribed, live reports every 2 s, clock set
  over NTP, "AWS refused the topic" detected for topics outside the policy
- The live backend report (`data_status: stale`) shows the "Data stale" face

| Open item | Who | Notes |
|---|---|---|
| **Sim topic in the policy** | Pranav | Add `plantcare/team3/sim/pothos1/condition` to the `team3-display` policy (Subscribe on `topicfilter/...`, Receive on `topic/...`), then `topic plantcare/team3/sim/pothos1/condition` over serial or the setup page |
| Fresh sensor data | Anish / Pranav | The live report says the measurements are from 16:45 UTC and stale, so the real faces cannot be shown until the sensor publishes again |
| `details` and `watering.stage` | Team contract | Not shown yet; the watering face only follows `pump_on` |
| Reconnect after a Wi-Fi outage | — | Built in, not yet tested by switching the router off |
| Original (V1) board | — | Code path exists, untested |
| Power saving, OTA updates | — | Not planned yet |
