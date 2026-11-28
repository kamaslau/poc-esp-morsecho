# poc-esp-morsecho

[![License: AGPL v3](https://img.shields.io/badge/License-AGPL_v3-blue.svg)](https://www.gnu.org/licenses/agpl-3.0) [![Repository size](https://img.shields.io/github/repo-size/kamaslau/poc-esp-morsecho?color=56BEB8)](https://github.com/kamaslau/poc-esp-morsecho)

An ESP32-S3 that announces itself over MQTT/TLS and answers commands by blinking Morse code on its onboard RGB LED. One dev board, one WS2812, no display. A proof of concept, not a product: it answers one question — can a headless device be reached and acknowledged through the broker the site already runs — before anyone designs a panel or ships an app.

## Hardware

| Part               | Connection            | Note                                                                                                       |
| ------------------ | --------------------- | ---------------------------------------------------------------------------------------------------------- |
| ESP32-S3 dev board | USB-C to host, `COM3` | native USB Serial/JTAG (`VID 303A:PID 1001`); compile with `CDCOnBoot=cdc` or sketch `Serial` stays silent |
| Onboard WS2812     | GPIO48                | RMT-driven RGB pixel, **not** a plain GPIO LED — `digitalWrite(GPIO2, HIGH)` produces no visible output    |
| Active buzzer      | `+` to 3V3, `-` to GPIO4 | low-level triggered: GPIO LOW completes the circuit and sounds; HIGH is silent                         |
| Wi-Fi              | 2.4 GHz station       | the radio is 2.4 GHz only; a 5 GHz-only SSID cannot be joined                                              |

The board is a QFN56 module with 8 MB PSRAM and 16 MB flash (rev v0.2). The image header is written as 4 MB because the stock partition table only addresses 4 MB; the remaining flash is unused here. The only extra wiring is the active buzzer on GPIO4; the LED is already on the board.

## Topics

Both run at QoS 1. `device/state` is retained, so a subscriber that arrives late still learns the device is present without waiting for a reconnect.

| Topic            | Direction | Retained | Payload                          |
| ---------------- | --------- | -------- | -------------------------------- |
| `system/command` | subscribe | no       | `sos`, `livez`, or anything else |
| `device/state`   | publish   | yes      | `online`                         |

### Payloads

| Payload       | Morse         | Colour | Meaning                       |
| ------------- | ------------- | ------ | ----------------------------- |
| `sos`         | `... --- ...` | red    | distress signal               |
| `livez`       | `.-.`         | green  | letter R, liveness check      |
| anything else | `.... ....`   | white  | HH, "copy that, unrecognised" |

Payloads are single words, so a rule can compare them. Playback events and diagnostics go to the serial log, not into `device/state`. The command topic is deliberately not retained: replaying `sos` to a device that reconnects would blink it for nobody.

## LED and buzzer signals

The single onboard WS2812 carries traffic and fault state; the active buzzer mirrors the visual rhythm. Faults are latched solid colours and outrank every Morse pattern — and are **completely silent**.

| State            | Colour / pattern            | Buzzer       | Trigger                                                    |
| ---------------- | --------------------------- | ------------ | ---------------------------------------------------------- |
| Message sent     | blue `.-.-.` (AR)           | follows LED  | Any MQTT publish, e.g. the `online` state                  |
| Message received | blue `.-.` (R)              | follows LED  | Any MQTT message on a subscribed topic                     |
| `sos`            | red `... --- ...`           | follows LED  | After the blue R above, on the command topic               |
| `livez`          | green `.-.`                 | follows LED  | After the blue R above, on the command topic               |
| Unknown payload  | white `.... ....` (HH)      | follows LED  | After the blue R above, on the command topic               |
| Network fault    | solid orange                | silent       | Wi-Fi disconnected or MQTT link lost; cleared on reconnect |
| Business fault   | solid yellow                | silent       | MQTT subscribe/publish returns packet id 0                 |
| Hardware fault   | solid red                   | silent       | LittleFS mount, PSRAM or LED mutex init fails              |

Fault priority is hardware > business > network. A red `sos` is a blinking pattern, while a hardware fault is solid red and outranks it. Latching a fault drops queued patterns so a stale flash cannot replay after the fault clears. All patterns are non-blocking: MQTT callbacks enqueue from their own task and `loop()` drives playback with `millis()`. Each pattern finishes with a 1 s dark gap before the next one starts.

The buzzer is driven from `show()`, the single exit point for every LED transition, so sound and light switch in the same call. The 1 s inter-group gap is silent as well. A latched fault is the exception: the LED holds its solid colour while the buzzer is explicitly muted, so a fault is visible but never audible. The boot self-test beeps three short tones in step with its white blinks.

### No buzzer fitted

The buzzer is optional. A one-wire active buzzer has no feedback path, so availability is declared with `BUZZER_ENABLED` in `config.h` rather than probed at runtime. With `BUZZER_ENABLED 0` the sketch logs `[buzzer] unavailable (BUZZER_ENABLED=0); LED-only, continuing` once at boot, reports `buzzer=0` in the self-check line, compiles out every buzzer write, and keeps MQTT and LED signalling untouched. An unavailable buzzer is a supported configuration — it never latches a hardware fault and never stops the device. To report the condition upstream, read the boot log; `device/state` stays reserved for the retained presence bit.

## Usage

`WIFI_SSID`, `WIFI_PASSWORD`, `MQTT_HOST`, `MQTT_USER` and `MQTT_PASS` are required. They live in `secrets.h`, which is gitignored. There is no built-in default — a default that works is a credential sitting in a public repository.

```shell
cp secrets.example.h secrets.h   # fill in Wi-Fi and MQTT credentials
# ca_cert.h already contains the DigiCert Global Root G2 CA in PEM form
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
```

The broker is addressed as `host:8883` using plain MQTT over TLS, not WebSocket. The client verifies the server against the CA in `ca_cert.h` and does not skip verification. Port 8084 is for WebSocket clients and is unused here.

Wi-Fi reconnection is owned by the sketch, not by the SDK auto-reconnect. While the link is down, the retry loop calls `WiFi.begin()` after 2 s, then 4 s, 8 s and so on, capped at 60 s. The delay resets to 2 s when the link returns; it is not carried into the next outage. Each attempt is logged as `[wifi] reconnect attempt=N wait=... ms`, and `[wifi] retry loop ended after N attempt(s)` marks recovery.

### Morse timing

Unit = 200 ms: dot = 1 unit on, dash = 3 units on, 1 unit off between elements, 3 units off between letters. `sos` takes about 5.4 s, `livez` about 1.4 s, `HH` about 3.4 s. Every queued pattern then ends with a 1 s dark gap, so a received `livez` reads as blue R, pause 1 s, green R, pause 1 s — with the buzzer following the same on/off edges and staying quiet during both pauses. `sos` flashes red, `livez` green, and the unknown-command `HH` reply stays white; FastLED handles the WS2812 GRB byte order. A three-blink white self-test with three matching beeps at boot confirms both output paths without needing an MQTT command.

## Verify

Three commands, in the order the failures actually happen.

```shell
# 1. No secrets.h: compilation refuses to start rather than shipping a working credential.
mv secrets.h secrets.h.bak
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .; echo "exit=$?"
# error: "copy secrets.example.h to secrets.h and fill in the credentials"
mv secrets.h.bak secrets.h

# 2. Credentials present but SSID not broadcasting: logs why, keeps retrying.
arduino-cli monitor -p COM3 -b 115200
# [wifi] status=1   (NO_SSID_AVAIL: AP hidden, powered off, or 5 GHz only)

# 3. Fully wired: the LED blinks and says so.
#    The chain roots in DigiCert Global Root G2, which ships with every
#    mainstream trust store, so mosquitto needs no --cafile here. If the host
#    store lacks it, export the copy the firmware verifies against:
#      sed -n 's/^ *"\(.*\)\\n".*$/\1/p' ca_cert.h > ca_cert.pem
mosquitto_sub -h "$HOST" -p 8883 -u "$USER" -P "$PASS" -t 'device/#' -v &
mosquitto_pub -h "$HOST" -p 8883 -u "$USER" -P "$PASS" \
  -q 1 -t system/command -m livez
# device/state online          (retained, qos=1)
# [mqtt] message system/command qos=1 retain=0 payload=livez
# [led] playing Morse: .-.
```

Reconnect behaviour has no command of its own — cut the Wi-Fi for 30 seconds and watch the log: `status=1` while the AP is absent, then `[wifi] reconnect attempt=1 wait=2000 ms`, `attempt=2 wait=4000 ms`, and so on, followed by a new IP, a fresh SUBACK and a republished `online` when it returns. The next outage starts again at 2 s. Without the republish, a device that saw one blip would stay silent until someone power-cycled it.

## Why this shape

**Two words, not a status sentence.** `online` is a fact a rule can compare. Folding Wi-Fi status, MQTT state and log rotation into the state payload would leave every consumer parsing free text to answer a yes/no question. Diagnostics belong on the serial log and in the on-device file log.

**A retained state, not a retained command.** Replaying `sos` to a device that reconnects would blink it for nobody. The retained value is the presence bit, which is readable at any time without a round trip.

**Morse as the acknowledgement channel.** The board has no display. The WS2812 is already there, so a command can be confirmed at a glance; the optional active buzzer adds the same confirmation by ear for someone not looking at the board. `sos` is the obvious distress pattern; `livez` is a liveness check that prints an R — distinct enough from SOS to tell the two apart without counting dots. An unrecognised payload gets HH ("copy that, unrecognised") instead of silence, so a typo still produces a visible and audible reply rather than looking like a dead device.

**An active buzzer, muted on faults.** An active buzzer needs only one GPIO and a single `digitalWrite` per edge; a passive one would require a PWM channel and a continuous square wave for the same Morse rhythm. Since Morse encodes dots and dashes in duration, not pitch, the fixed tone is sufficient. The buzzer is driven from `show()`, so it cannot drift out of step with the LED; latched faults bypass the sound path entirely, keeping a fault state visible without a perpetual alarm. `BUZZER_ACTIVE_HIGH` records the wiring polarity: `+` on 3V3 and `-` on GPIO4 means the pin sinks current and LOW sounds.

**Native USB CDC, not hardware Serial.** On this board `Serial` maps to the USB Serial/JTAG peripheral only when `CDCOnBoot=cdc` is set. Without it the ROM bootloader talks but the sketch is silent, which looks exactly like a bricked board.

**Compile with `PSRAM=opi`.** The board has 8 MB OPI PSRAM, but the ESP32 core defaults to `PSRAM=disabled`. Leaving the default makes `psramFound()` return false at boot, which latches the hardware fault and holds the LED solid red — masking every Morse pattern. The check is real: a missing PSRAM is exactly the kind of hardware fault the red state exists to report.

**Bounded logs, FIFO eviction.** Every log line is mirrored to LittleFS in numbered files, 8 KB each, 8 files maximum — a hard cap of 64 KB. When a file fills, a new one opens; when the count would exceed 8, the lowest-numbered (oldest) file is deleted first. A mutex protects the state because MQTT callbacks and the main loop run on different cores. The first rotation implementation pruned before creating the new file and left 9 files (65645 bytes); pruning to `LOG_MAX_FILES - 1` fixed it. The stress test wrote 1200 lines (~150 KB) and ended at `files=8 total=64980`.

**Wi-Fi backoff is local to the retry loop.** The SDK auto-reconnect is disabled so the sketch controls `WiFi.begin()` itself. The first retry waits 2 s and each failed attempt doubles the wait up to 60 s; a successful link tears down the loop and resets the delay. A later outage therefore starts from 2 s again instead of inheriting a long delay from the previous one.

**No last will yet.** A device that loses power leaves a stale retained `online`. For this POC the `livez` command is the liveness check; a production version should set an MQTT last will so the broker publishes `offline` on our behalf.

**Secrets outside the sketch.** `config.h` refuses to compile without `secrets.h`. A working credential in a public repository is a credential that will be used, so the example file contains placeholders only.

## License

AGPL-3.0 — see [LICENSE](./LICENSE).

---

Built by [Kamas Lau](https://www.kamaslau.com/works?utm_source=github&utm_medium=repo-readme&utm_campaign=always-on&utm_content=poc) — I do this for foreign companies operating in China, on their own infrastructure.
