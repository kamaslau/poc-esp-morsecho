# AGENTS.md — poc-esp-morsecho project history

For anyone picking up this repository: README describes the current behaviour; this file records **why the code looks the way it does** and which failures have already been diagnosed, so the same ground is not covered twice.

## Scope

An ESP32-S3 board announces itself over MQTT/TLS and acknowledges commands by blinking Morse code on its onboard WS2812. No display, no extra wiring. The POC answers one question: can a headless device be reached and acknowledged through the broker the site already runs, before anyone designs a panel or ships an app?

The repository name follows the same `poc-<hardware>-<capability>` pattern as `kamaslau/poc-raspi-pca9685-barrier-gate`. It is shorter and more searchable than the earlier candidates, and "morsecho" conveys morse + echo.

## Journey

1. **Hardware discovery.** The board is attached over USB and enumerates as `VID 303A:PID 1001` (native USB Serial/JTAG, COM3). It is a QFN56 module with 8 MB PSRAM and 16 MB flash (rev v0.2). The onboard LED was first assumed to be a plain GPIO2 LED; it is actually a WS2812 on GPIO48.

2. **First firmware and MQTT choice.** The requirement was TLS on port 8883, a retained QoS 1 publish of `device/state = online`, and `sos` on `system/command` producing Morse SOS. `PubSubClient` only supports QoS 0 publishes, so it was replaced by `espMqttClient`, whose network loop runs in a dedicated FreeRTOS task. The CA is `DigiCert Global Root G2`; verification is never skipped. Port 8084 is WebSocket and is unused.

3. **Toolchain and flashing.** `esptool` was missing and had to be installed. The ESP32 core archive was repeatedly truncated, so it was pre-downloaded through ghproxy and size-checked. `EspMQTTClient` was installed by mistake and replaced with the correct `espMqttClient`. Silent serial output was caused by a missing `CDCOnBoot=cdc`; stale bootloader/partition data required a full flash of bootloader, partition table and app.

4. **Network onboarding.** A 5 GHz SSID cannot be joined by this 2.4 GHz radio. A 2.4 GHz WPA3 hotspot produced IP `10.109.239.86`. The client id was initially all zeros because `WiFi.macAddress()` was read before radio init; it now uses `ESP.getEfuseMac()` and resolves to `esp32s3-c768cc`.

5. **LED and command expansion.** After "sos sent but no blink" was reported, the LED type was corrected to FastLED/RMT on GPIO48. `livez` was added for Morse R (`.-.`). Command flashes were initially white; they now use red for `sos` and green for `livez`, with FastLED handling the WS2812 GRB byte order.

6. **README and device logs.** README was rewritten in the style of the reference repository: badge, Hardware, Topics, Usage, Verify, Why this shape, License. Serial output is mirrored to numbered LittleFS files, 8 KB each, at most 8 files (64 KB hard cap), FIFO deletion of the oldest file, protected by a FreeRTOS mutex. The first rotation pruned before creating the new file and left 9 files (65645 bytes). Pruning to `LOG_MAX_FILES - 1` made a 1200-line stress test (~150 KB) settle at `files=8 total=64980`.

7. **Traffic signals and faults.** Any publish queues blue AR (`.-.-.`); any received message queues blue R (`.-.`) before the command's red, green or white Morse. Faults are latched solid colours: hardware red, business yellow, network orange, priority hardware > business > network. Latching drops queued patterns; clearing a fault does not, so recovery traffic stays visible. MQTT callbacks only enqueue; `loop()` drives playback with `millis()`. The default core setting `PSRAM=disabled` made `psramFound()` fail and latched a red hardware fault, masking every pattern; builds must use `PSRAM=opi`.

8. **Unknown-command reply.** Unknown payloads on `system/command` now queue white HH (`....  ....`, "copy that, unrecognised") after the universal blue R. An unknown payload is not a fault, so it does not latch yellow. The Morse player's space semantics were corrected: one space is a 1-unit element gap, two spaces are a 3-unit letter gap.

9. **Wi-Fi backoff.** SDK auto-reconnect was disabled so the sketch owns `WiFi.begin()`. The retry loop waits 2 s before its first attempt and doubles after each failed attempt up to 60 s. Backoff state is private to the loop and is torn down on success, so the next outage starts at 2 s rather than inheriting a long delay.

10. **Command topic boundary.** The user confirmed that `system/command` remains the command topic; `device/state` stays publish-only. A blinking red SOS is distinct from the solid red hardware fault, which still outranks every pattern.

11. **Inter-group gap.** Each queued pattern now ends with a 1 s dark gap (`MORSE_GROUP_GAP_MS`); the final element's off period is extended instead of adding another phase, so the pause is exactly 1 s from last blink to the next group. A received `livez` therefore shows blue R, 1 s dark, green R, 1 s dark. Latching a fault still resets the player immediately.

12. **Code-quality pass.** Morse strings and command colours are declared `extern` in the header and defined once in `status_led.cpp`; header-local `static const CRGB` objects otherwise produced a copy per translation unit. Unused diagnostics (`StatusLed::faults`, `DeviceLog::fileCount` / `totalBytes`) and an unused task handle were removed, the two identical traffic-blue constants were merged, and repeated backoff/log-capacity/reconnect literals were centralised.

## Constraints to read before changing code

| Constraint | Reason |
| --- | --- |
| Build and flash with `CDCOnBoot=cdc` | Otherwise sketch `Serial` never reaches USB |
| Build with `PSRAM=opi` | The core default disables PSRAM, latching the red hardware fault and hiding all Morse |
| Wi-Fi must be 2.4 GHz WPA3-Personal | The radio does not support 5 GHz; `REDMI Turbo 5 Max` is unusable |
| The onboard LED is GPIO48 WS2812 via FastLED/RMT, not GPIO2 | `digitalWrite` has no visible effect |
| `secrets.h` is never committed | `config.h` uses `__has_include` for a clear error; only the template ships |
| Morse codes use static storage | The queue stores `const char *`, never a stack `String` |
| Shared constants have one definition | `extern` in `status_led.h`, defined once in `status_led.cpp`; header-local `static const CRGB` duplicates the object per translation unit |
| Each pattern ends with a 1 s dark gap | Without it, blue R and the command reply run together; `MORSE_GROUP_GAP_MS` owns the separation |
| MQTT callbacks must not block | They run on the espMqttClient task and only enqueue and log |
| Latched faults outrank traffic patterns | Recovery traffic such as the republished `online` must still be visible, so clearing a fault keeps the queue |
| The command topic is not retained | Replaying `sos` after reconnect would blink at nobody; only `device/state` is retained |
| Wi-Fi backoff lives only in the retry loop | SDK auto-reconnect would bypass it; state must reset on every successful link |

## File map

- `poc-esp-morsecho.ino` — setup/loop, MQTT callbacks, command dispatch, Wi-Fi/MQTT reconnect state
- `status_led.h/.cpp` — WS2812 state machine, Morse queue, fault latching and priority
- `config.h` — non-sensitive settings, `secrets.h` guard, topics, GPIO, timing, log caps, Wi-Fi backoff
- `ca_cert.h` — DigiCert Global Root G2 PEM
- `log.h/.cpp` — serial + LittleFS dual write, FIFO rotation, mutex
- `secrets.example.h` — credential template; copy to `secrets.h` and fill in
- `README.md` — user-facing documentation; `AGENTS.md` — this file; `LICENSE` — AGPL-3.0

## Build and verification

```shell
cp secrets.example.h secrets.h   # fill in Wi-Fi and MQTT credentials
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
arduino-cli monitor -p COM3 -b 115200
```

End-to-end criteria: `device/state` is retained QoS 1 `online`; `sos`, `livez` and any unknown payload produce blue R, a 1 s dark gap, then red SOS, green R or white HH, followed by another 1 s gap; network fault is solid orange, business fault yellow, hardware fault red. With the AP absent, logs show `[wifi] reconnect attempt=N wait=... ms` with waits 2000, 4000, 8000 ... capped at 60000, followed by `[wifi] retry loop ended after N attempt(s)` on recovery.

## Not implemented

- MQTT last will: a power loss leaves a stale retained `online`. A production build should let the broker publish `offline`.
- Device logs have no remote read path; they are available on serial or by reading the filesystem.
