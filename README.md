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

Both run at QoS 1. `device/state` is retained, so a subscriber that arrives late still learns the device is present without waiting for a reconnect. The same topic carries the device's last will: if the client disappears without a clean disconnect — power cut, watchdog reset, radio loss — the broker publishes `offline` retained in its place.

| Topic            | Direction | Retained | Payload                          |
| ---------------- | --------- | -------- | -------------------------------- |
| `system/command` | subscribe | no       | `sos`, `livez`, or anything else |
| `device/state`   | publish   | yes      | `online`                         |
| `device/state`   | broker (last will) | yes | `offline`                    |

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

Fault priority is hardware > business > network. A red `sos` is a blinking pattern, while a hardware fault is solid red and outranks it. Latching a fault drops queued patterns so a stale flash cannot replay after the fault clears. All patterns are non-blocking: MQTT callbacks enqueue from their own task and `loop()` drives playback with `millis()`; the boot settle loop pumps the same `update()`, which is what plays the self-test before `loop()` exists. Each pattern finishes with a 1 s dark gap before the next one starts. A job enqueued while a pattern is playing waits for that pattern's trailing gap and then plays; `update()` emits `[led] play <code>` at that moment, which is the line to assert on when checking that a reply was really rendered — `[led] queued ...` only proves it was accepted into the queue.

The buzzer is driven from `show()`, the single exit point for every LED transition, so sound and light switch in the same call, including the silent 1 s gap. Latched faults mute it: the LED holds a solid colour while the buzzer stays quiet. The boot self-test beeps three short tones in step with its white blinks.

### No buzzer fitted

The buzzer is optional. A one-wire active buzzer has no feedback path, so availability is declared with `BUZZER_ENABLED` in `config.h` rather than probed at runtime. With `BUZZER_ENABLED 0` the audio path is compiled out, one `[buzzer] unavailable` line is logged at boot, and the self-check reports `buzzer=0`; MQTT and LED signalling continue without a hardware fault or abort. The condition is reported in the log, not in `device/state`.

## Runtime behaviour

**Boot.** The boot self-test is not a blocking loop: `StatusLed::begin()` only initialises the driver and the mutex, and the three white blinks are queued like a command reply. `setup()` then serves `BOOT_SETTLE_MS` (5 s) before it touches the radio, logging `[boot] settling 5000 ms before Wi-Fi start`, and renders the queued pattern from that wait — so the blink costs nothing on the critical path. The window itself belongs to everything that has to be up first — LittleFS mount, PSRAM check, the LED driver, the SDK's own tasks. Starting the radio from the first instruction races that bring-up: the first association is issued before the driver is ready, never completes, and the log reads like a network failure that did not happen. The credential copy in NVS is erased just before the first `begin()` for the same reason — a stored credential makes the driver start its own connection, and the `connect()` that follows is then ignored as "already connecting". The wait also runs the log flush, so the boot lines are on flash before the radio starts rather than after it — a board that wedges inside the window still has a log that says what it was doing. A healthy cold boot therefore reads `settling` → `status=6 (disconnected)` → `associated` → `connected` → `publish acknowledged`, reaching retained `online` about 11 s after power-on.

Wi-Fi status changes are logged by number **and** name, `[wifi] status=6 (disconnected)` or `[wifi] status=1 (no ssid)`, because `status=6` alone reads like a failure when it is one normal step of the boot.

**Reconnection.** The sketch owns Wi-Fi; SDK auto-reconnect is off. `secrets.h` holds a candidate list (`WIFI_APS_INIT`) with a numeric priority per network. The ESP32 station interface itself stores only one SSID/password pair, so `wifi_link` walks the list by descending priority: an absent or rejecting candidate falls through to the next one immediately, and the backoff starts only after every candidate in that round has failed. Equal priorities keep their declaration order. Each attempt logs `[wifi] trying <ssid> priority=<n>`, so the selected path is visible without exposing the password. Attempts then double from 2 s, and the ceiling depends on why the round failed. An all-absent round (`no ssid`) stops at 8 s: each attempt costs one scan and an AP may come back at any moment, so waiting a full minute to notice is not a recovery. A round in which any AP was present but rejected the association climbs to 60 s, because hammering a counterpart that is already refusing does not help. The schedule resets when the link returns and is not carried into the next outage. Each completed round logs its outcome, `[wifi] attempt failed: no ssid, next in 8000 ms`, and `[wifi] retry loop ended after N attempt(s)` marks recovery. No retry is issued while an attempt is open; an attempt closes on a link, on a terminal status, or after `WIFI_ATTEMPT_TIMEOUT_MS` (6 s) as a fallback. A terminal status is believed only once the attempt is `WIFI_SCAN_GRACE_MS` (3 s) old, because the driver keeps the previous verdict until it produces a new one. A second `begin()` during an attempt makes the driver abort the first one, which is how a healthy boot used to end up looking like a failure.

MQTT reconnection follows the same shape: 2 s after a drop, doubling to 60 s, reset on a successful connection or a fresh Wi-Fi link. A flat interval is not enough there because a broker that is throttling or banning a client id completes the handshake and drops it a moment later — retrying every few seconds keeps the penalty alive, while a doubling delay lets it expire. Attempts log as `[mqtt] connecting (attempt N, interval ... ms)`, and the drop reason is logged by name (`reason=TCP disconnected`) rather than as a number.

**Link settings.** Modem sleep is disabled (`WIFI_POWER_SAVE 0`). It would save roughly 20-30 mA but adds up to ~300 ms of latency to inbound packets, which lands directly on the command round trip; the boot log reports the setting as `[boot] wifi power save=0`. The board is mains-powered, so responsiveness wins — switch the flag to 1 for a battery build.

**Bounded queues.** The MQTT and Wi-Fi callbacks never touch LittleFS: they format lines into a 16-slot deferred queue that `loop()` drains. The Morse queue holds 7 patterns. Both queues are bounded, and overflow is reported once per drain as `[log] deferred queue full, dropped=N line(s)` and `[led] Morse queue full, dropped=N pattern(s)` rather than failing silently.

**Idle work is zero.** `loop()` runs every 10 ms, so an unconditional lock per tick would be 300 mutex round trips a second for a device that is usually doing nothing. `DeviceLog::flush()` and `StatusLed::update()` check a lock-free flag first — an atomically counted deferred line, and a `dirty` bit that every producer sets. An idle device takes no lock at all: the ring lock is taken only when something is queued, and the LED lock only while a pattern plays or a fault changes. `update()` clears `dirty` while holding the LED mutex and only when the queue has been drained, so a job queued from the MQTT task during playback keeps the flag until the Idle tick after the current pattern. `takeDroppedJobs()` is lock-free by construction, since it swaps the counter to zero instead of reading a value another core is incrementing.

**Best-effort serial.** The USB CDC transmit path blocks when a host has the port open and stops reading: the core can wait up to 20 × 100 ms per line before giving up. A stalled log line would then lengthen a Morse element or delay a retry, so the sketch sets the transmit timeout to 0 and lets the serial copy drop bytes. The file on LittleFS is the authoritative copy and is never dropped for this reason.

### Morse timing

Unit = 200 ms: dot = 1 unit on, dash = 3 units on, 1 unit off between elements, 3 units off between letters. From first flash to the end of its trailing gap, `sos` occupies about 6.2 s, `livez` about 2.4 s, `HH` about 4.4 s. The playback clock advances by the nominal element duration rather than by the loop timestamp, so a 10 ms tick does not accumulate drift across a long pattern. Every queued pattern ends with a 1 s dark gap, so a received `livez` reads as blue R, pause 1 s, green R, pause 1 s — with the buzzer following the same on/off edges and staying quiet during both pauses. A three-blink white self-test with three matching beeps at boot confirms both output paths without needing an MQTT command; it is queued like a reply and played by the settle loop, so it also proves the queue and the playback engine.

## Usage

`WIFI_APS_INIT` (at least one `{ssid, password, priority}` entry) and `MQTT_HOST`, `MQTT_USER` and `MQTT_PASS` are required. They live in `secrets.h`, which is gitignored. There is no built-in default — a default that works is a credential sitting in a public repository.

### Toolchain

The build was last verified against these versions; each was already the newest stable release upstream.

| Component | Version | Install / check |
| --- | --- | --- |
| `arduino-cli` | 1.6.0 | `arduino-cli version` |
| `esp32:esp32` core | 4.0.0 | `arduino-cli core install esp32:esp32@4.0.0` |
| FastLED | 3.10.10 | `arduino-cli lib install FastLED@3.10.10` |
| espMqttClient | 1.7.3 | `arduino-cli lib install --git-url https://github.com/bertmelis/espMqttClient.git#v1.7.3` |
| Async TCP | 3.6.1 | dependency of espMqttClient, installed with it |

There is deliberately no `sketch.yaml`. Adding one switches `arduino-cli` into profile mode, and a profile can only resolve libraries from the official index — which does not carry `espMqttClient`, so the build stops with `fatal error: espMqttClient.h: No such file or directory`. Pin the versions above instead.

```shell
cp secrets.example.h secrets.h   # fill in Wi-Fi and MQTT credentials
# ca_cert.h already contains the DigiCert Global Root G2 CA in PEM form
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
```

The broker is addressed as `host:8883` using plain MQTT over TLS, not WebSocket. The client verifies the server against the CA in `ca_cert.h` and does not skip verification. Port 8084 is for WebSocket clients and is unused here.

## Verify

Three commands, in the order the failures actually happen.

```shell
# 1. No secrets.h: compilation refuses to start rather than shipping a working credential.
mv secrets.h secrets.h.bak
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .; echo "exit=$?"
# error: "copy secrets.example.h to secrets.h and fill in the credentials"
mv secrets.h.bak secrets.h

# 2. Credentials present but no candidate SSID broadcasting: logs why, keeps retrying.
arduino-cli monitor -p COM3 -c 115200
# (the LED blinks its self-test, then stays dark: the boot settle window)
# [wifi] status=1 (no ssid)   (AP hidden, powered off, or 5 GHz only)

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
# [led] queued blue R (received)
# [led] queued command Morse: .-.
# [led] play .-.                  (blue R actually played)
# [led] play .-.                  (green R reply actually played)
```

Reconnect behaviour has no command of its own — cut the Wi-Fi for 30 seconds and watch the log: `status=1 (no ssid)` while the AP is absent, then `[wifi] attempt failed: no ssid, next in 4000 ms`, `[wifi] reconnect attempt=1 wait=4000 ms`, `next in 8000 ms` and so on, staying at the 8 s ceiling. When the AP returns the next attempt associates within about ten seconds, followed by a new IP, a fresh SUBACK and a republished `online`. Without the republish, a device that saw one blip would stay silent until someone power-cycled it. A dropped link starts again at the base delay and retries immediately.

To check the last will, watch `device/state` and pull the USB cable: `offline` arrives once the broker's 15 s keepalive expires — observed between 12 s and 22 s, bounded by 1.5 × keepalive — and `online` returns when the board boots again. A board that is reset while the broker connection is still alive produces `offline` and `online` within the same second — session takeover publishes the previous connection's will.

## Why this shape

**Morse as the acknowledgement channel.** The board has no display, so the WS2812 carries the reply; the optional buzzer adds the same rhythm by ear. `sos` is the distress pattern, `livez` prints an R for liveness, and an unrecognised payload gets HH rather than silence so a typo still looks like a reply. The state topic stays a single comparable word (`online`), with diagnostics on the serial and file logs.

**An active buzzer, muted on faults.** Morse encodes dots and dashes in duration, not pitch, so a fixed-tone active device needs one GPIO and no PWM. Driving it from `show()` keeps sound and light in step; latched faults bypass the sound path so a fault is visible without a perpetual alarm. `BUZZER_ACTIVE_HIGH` records the polarity (`+` on 3V3, `-` on GPIO4 means LOW sounds).

**Compile with `PSRAM=opi`.** The ESP32 core defaults to `PSRAM=disabled`; leaving it makes `psramFound()` false at boot, latching the solid-red hardware fault that masks every Morse pattern.

**A boot that does not lie.** The board blinks its self-test, then stays dark until the settle window ends and the first association is issued, and that is on purpose: a log that reports a failure the board never had is worse than a boot that takes five seconds longer. The settle window and the attempt state machine described under *Runtime behaviour* are what keep it honest. The cost is about five seconds of extra time-to-online and one extra flag in `loop()`; the alternative was a boot that photographs as a failure.

**Bounded logs, FIFO eviction.** Serial output mirrors to LittleFS in 8 KB numbered files, 8 files maximum (64 KB cap), oldest deleted first. A mutex protects rotation because MQTT callbacks and the main loop run on different cores. The active file stays open between lines, so a line costs one `write` instead of an open, a write and a close. LittleFS commits in whole blocks, so the handle is synced at most once per second (`LOG_SYNC_INTERVAL_MS`): a power cut loses at most the last second of log, where syncing every line would rewrite a 4 KB block per line. That commit has exactly one owner — the flush that runs on every loop tick — so a burst of lines cannot trigger a sync per line.

**Modules with one job each.** `wifi_link` owns association attempts and the Wi-Fi schedule, `mqtt_link` owns the session, the announce and the command buffer, `status_led` and `log` own the two outputs, and the sketch keeps only boot order and command policy. `backoff.h` holds the doubling schedule both links share, so the ceiling rule and the clamping live in one place. This is not decoration: the link state machines are the part worth copying into the next POC, and they are easier to review on their own than buried between `setup()` and `loop()`.

**A last will instead of a stale `online`.** A retained `online` outlives the device that published it, so a power cut would leave a subscriber believing the board is alive. The connect packet therefore registers a retained `offline` on the same topic: the broker publishes it when the connection ends any way other than a clean DISCONNECT, and the device's next boot republishes `online`. A hard power cut leaves the broker's socket half-open, so the will fires when the keepalive expires — observed at 12 s to 22 s, bounded by 1.5 × keepalive — or immediately when the device already reconnected, because session takeover publishes the previous connection's will. Cost is one line in `setup()`; the alternative, a heartbeat topic with expiry, needs a subscriber that understands expiry.

## License

AGPL-3.0 — see [LICENSE](./LICENSE).

---

Built by [Kamas Lau](https://www.kamaslau.com/works?utm_source=github&utm_medium=repo-readme&utm_campaign=always-on&utm_content=poc) — I do this for foreign companies operating in China, on their own infrastructure.
