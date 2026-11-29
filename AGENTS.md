# AGENTS.md — poc-esp-morsecho project history

For anyone picking up this repository: README describes the current behaviour; this file records **why the code looks the way it does** and which failures have already been diagnosed, so the same ground is not covered twice.

## Scope

An ESP32-S3 board announces itself over MQTT/TLS and acknowledges commands by blinking Morse code on its onboard WS2812. No display, no extra wiring. The POC answers one question: can a headless device be reached and acknowledged through the broker the site already runs, before anyone designs a panel or ships an app?

The repository name follows the same `poc-<hardware>-<capability>` pattern as `kamaslau/poc-raspi-pca9685-barrier-gate`. It is shorter and more searchable than the earlier candidates, and "morsecho" conveys morse + echo.

## Journey

1. **Hardware discovery.** The board is attached over USB and enumerates as `VID 303A:PID 1001` (native USB Serial/JTAG, COM3). It is a QFN56 module with 8 MB PSRAM and 16 MB flash (rev v0.2). The onboard LED was first assumed to be a plain GPIO2 LED; it is actually a WS2812 on GPIO48.

2. **First firmware and MQTT choice.** The requirement was TLS on port 8883, a retained QoS 1 publish of `device/state = online`, and `sos` on `system/command` producing Morse SOS. `PubSubClient` only supports QoS 0 publishes, so it was replaced by `espMqttClient`, whose network loop runs in a dedicated FreeRTOS task. The CA is `DigiCert Global Root G2`; verification is never skipped. Port 8084 is WebSocket and is unused.

3. **Toolchain and flashing.** `esptool` was missing and had to be installed. The ESP32 core archive was repeatedly truncated, so it was pre-downloaded through ghproxy and size-checked. `EspMQTTClient` was installed by mistake and replaced with the correct `espMqttClient`. Silent serial output was caused by a missing `CDCOnBoot=cdc`; stale bootloader/partition data required a full flash of bootloader, partition table and app.

4. **Network onboarding.** A 5 GHz SSID cannot be joined by this 2.4 GHz radio. A 2.4 GHz WPA3 hotspot produced a local DHCP address. The client id was initially all zeros because `WiFi.macAddress()` was read before radio init; it now uses `ESP.getEfuseMac()` and resolves to `esp32s3-xxxxxx`.

5. **LED and command expansion.** After "sos sent but no blink" was reported, the LED type was corrected to FastLED/RMT on GPIO48. `livez` was added for Morse R (`.-.`). Command flashes were initially white; they now use red for `sos` and green for `livez`, with FastLED handling the WS2812 GRB byte order.

6. **README and device logs.** README was rewritten in the style of the reference repository: badge, Hardware, Topics, Usage, Verify, Why this shape, License. Serial output is mirrored to numbered LittleFS files, 8 KB each, at most 8 files (64 KB hard cap), FIFO deletion of the oldest file, protected by a FreeRTOS mutex. The first rotation pruned before creating the new file and left 9 files (65645 bytes). Pruning to `LOG_MAX_FILES - 1` made a 1200-line stress test (~150 KB) settle at `files=8 total=64980`.

7. **Traffic signals and faults.** Any publish queues blue AR (`.-.-.`); any received message queues blue R (`.-.`) before the command's red, green or white Morse. Faults are latched solid colours: hardware red, business yellow, network orange, priority hardware > business > network. Latching drops queued patterns; clearing a fault does not, so recovery traffic stays visible. MQTT callbacks only enqueue; `loop()` drives playback with `millis()`. The default core setting `PSRAM=disabled` made `psramFound()` fail and latched a red hardware fault, masking every pattern; builds must use `PSRAM=opi`.

8. **Unknown-command reply.** Unknown payloads on `system/command` now queue white HH (`....  ....`, "copy that, unrecognised") after the universal blue R. An unknown payload is not a fault, so it does not latch yellow. The Morse player's space semantics were corrected: one space is a 1-unit element gap, two spaces are a 3-unit letter gap.

9. **Wi-Fi backoff.** SDK auto-reconnect was disabled so the sketch owns `WiFi.begin()`. The retry loop waits 2 s before its first attempt and doubles after each failed attempt up to 60 s. Backoff state is private to the loop and is torn down on success, so the next outage starts at 2 s rather than inheriting a long delay.

10. **Command topic boundary.** The user confirmed that `system/command` remains the command topic; `device/state` stays publish-only. A blinking red SOS is distinct from the solid red hardware fault, which still outranks every pattern.

11. **Inter-group gap.** Each queued pattern now ends with a 1 s dark gap (`MORSE_GROUP_GAP_MS`); the final element's off period is extended instead of adding another phase, so the pause is exactly 1 s from last blink to the next group. A received `livez` therefore shows blue R, 1 s dark, green R, 1 s dark. Latching a fault still resets the player immediately.

12. **Code-quality pass.** Morse strings and command colours are declared `extern` in the header and defined once in `status_led.cpp`; header-local `static const CRGB` objects otherwise produced a copy per translation unit. Unused diagnostics (`StatusLed::faults`, `DeviceLog::fileCount` / `totalBytes`) and an unused task handle were removed, the two identical traffic-blue constants were merged, and repeated backoff/log-capacity/reconnect literals were centralised.

13. **Active buzzer on GPIO4.** The module was bench-tested on 3V3/GND for a continuous tone, then wired with `+` on 3V3 and `-` on GPIO4 — the pin sinks current, so LOW sounds and HIGH is silent (`BUZZER_ACTIVE_HIGH 0`). A passive buzzer was rejected: Morse encodes dot/dash in duration, not pitch, so a fixed-tone active device needs only one GPIO and no PWM. Synchronisation is a single hook in `show()`, the one exit point for all LED transitions; sound follows the same edges including the 1 s group gap. Faults are the deliberate exception: `update()` sets `buzzerMuted` from the active fault mask before rendering, so a latched solid colour is completely silent. Only the main loop writes the pin, so no new cross-core state was introduced. The boot self-test now beeps in step with its three white blinks.

14. **Buzzer unavailability is non-fatal.** A one-wire active buzzer cannot be probed at runtime, so `BUZZER_ENABLED` in `config.h` declares whether the module is fitted. With it set to 0 the audio path is compiled out, `StatusLed::begin()` logs a single `[buzzer] unavailable ... LED-only, continuing` line and the boot self-check reports `buzzer=0`. LED signalling and MQTT continue unchanged: no `FAULT_HARDWARE` latch, no abort. Reporting stays in the serial log, the established diagnostic channel; `device/state` keeps its retained `online` contract.

15. **Hardening pass (toolchain audit, defect sweep, performance).** Toolchain found already at the newest stable releases — `arduino-cli` 1.6.0, `esp32:esp32` 4.0.0, FastLED 3.10.10, espMqttClient 1.7.3 — so the work moved to defects and behaviour. A `sketch.yaml` was written and then removed: profile mode resolves libraries only from the official index, which does not carry espMqttClient, and the build stopped at `fatal error: espMqttClient.h: No such file or directory`. Five defects were fixed. (a) `setFault()` used to write `phase` and `queueHead`/`queueTail` from the MQTT task while `update()` read them on the loop task; a latch now sets `queueResetPending` and `update()` applies it on the owning task. (b) `update()` takes `stateMutex` with `portMAX_DELAY`; a timed take could fail and paint a traffic colour over a latched fault. (c) The command payload moved from a `String` to a 65-byte buffer with an explicit in-place trim, removing a heap allocation per fragment on the MQTT task and an unbounded growth path; over-long payloads truncate and answer HH. (d) The AR "sent" blink now fires only when `publish()` returned a packet id. (e) The Morse clock advances by the nominal element duration (`startNextElement(startAt)`, `phaseStart += onMs`) instead of re-reading `millis()`, so a 10 ms tick no longer adds up to a tick of drift per element. Separately, MQTT reconnect gained the same doubling backoff as Wi-Fi (2 s → 60 s, reset on success or a new link): a client-id takeover left the device in a flat 5 s reconnect loop that the broker answered by dropping every handshake, and the fixed interval kept that penalty alive. Disconnect reasons are now logged by name, Wi-Fi modem sleep is off (`WIFI_POWER_SAVE 0`) and reported as `[boot] wifi power save=0`. Verified on device: 6/6 command paths, both drop counters unchanged at `dropped=33` / `dropped=63`, and recovery from an induced takeover in one attempt.

16. **Last will, orphan dependency, log handle.** Three follow-ups from the previous round. (a) **MQTT last will.** `setWill(TOPIC_STATE, 1, true, STATE_OFFLINE)` is registered in `setup()`, so the broker publishes a retained `offline` whenever the connection ends without a DISCONNECT, and the next boot republishes `online`. The payload must be a string literal or any other permanently live buffer: `espMqttClient` stores the pointer, not a copy (`MqttClientSetup.h:45`). Verified on device by halting the app in the ROM downloader for 40 s: retained `online` at 8 s, will delivered at 16.2 s (keepalive expiry), retained `offline` at 30 s and still `offline` at 40 s, then retained `online` 6 s after `esptool run`. A plain reset shows `offline` and `online` 70 ms apart because session takeover publishes the old connection's will at the new CONNECT — that is the broker, not the firmware, and it is why the halt test is the meaningful one. (b) **`PubSubClient` 2.8 removed.** It was the first client tried and rejects QoS 1 publishes; nothing in the repository referenced it, so it was only occupying the library directory. `arduino-cli lib uninstall PubSubClient` left `Async TCP`, `espMqttClient` and `FastLED`, and the sketch rebuilt to the same 1144467 bytes. (c) **Log handle reuse.** `DeviceLog` now keeps the active `File` open and syncs it at most once per `LOG_SYNC_INTERVAL_MS` (1 s) instead of opening, writing and closing per line; `fileName()` formats into a fixed buffer so rotation allocates nothing. A short write closes the handle so the next line reopens. Verified after erasing the partition: 160 commands produced 122 command lines across one rotation (two files), no malformed lines, no `[log] short write` and no open failures. Reading the partition back also shows what the old code paid: LittleFS rewrites a whole block per sync, so a raw scan of the image finds 22 copies of the boot header — one per sync while the file was still under 4 KB, versus one per line before.

17. **A quiet boot.** The cold-boot log used to read as a failure — `status=6`, `[wifi] disconnected`, `[led] fault network latched`, then `reconnect attempt=1` — although the link came up a second later. Three causes. (a) The radio started in the first instructions after the self-check, racing LittleFS, PSRAM, the LED driver and the SDK's own tasks; `setup()` now waits `BOOT_SETTLE_MS` (5 s) and logs `[boot] settling 5000 ms before Wi-Fi start`. (b) The credential copy in NVS made the driver start its own connection the instant the STA came up, so the sketch's `WiFi.begin()` was treated as "already connecting" and did nothing; `WiFi.disconnect(true, true)` before the first `begin()` erases it. Before the erase, 2 of 3 cold boots stalled for the whole 6 s window; after it, 4 of 4 associated on the first attempt. (c) The retry loop issued a second `begin()` 2 s into an attempt, which the driver rejects ("sta is connecting, cannot set config") and which aborts the first attempt — the old 2 s cadence hid the stall and then reported the abort as a failure. Attempts now have explicit state: `beginWifiAttempt()` sets `wifiAttemptOpen`, `updateWifiAttemptState()` closes it on a link, on a terminal status (no SSID / connect failed / connection lost) or after `WIFI_ATTEMPT_TIMEOUT_MS` (6 s), and no retry is issued while it is open. A failed attempt latches orange; an expired window and a boot-time "disconnected" notification do not, because neither is a fault. Status lines now carry names (`status=6 (disconnected)`). Verified: 4/4 cold boots clean, retained `online` about 12 s after power-on, `regress.mjs` 6/6, and the last will still fires (app halted → `offline` at 22 s, retained; reboot → `online`).

## Constraints to read before changing code
| Constraint | Reason |
| --- | --- |
| Build and flash with `CDCOnBoot=cdc` | Otherwise sketch `Serial` never reaches USB |
| Build with `PSRAM=opi` | The core default disables PSRAM, latching the red hardware fault and hiding all Morse |
| Wi-Fi must be 2.4 GHz WPA3-Personal | The radio does not support 5 GHz; a 5 GHz-only handset cannot serve as the AP |
| The onboard LED is GPIO48 WS2812 via FastLED/RMT, not GPIO2 | `digitalWrite` has no visible effect |
| `secrets.h` is never committed | `config.h` uses `__has_include` for a clear error; only the template ships |
| Morse codes use static storage | The queue stores `const char *`, never a stack `String` |
| Shared constants have one definition | `extern` in `status_led.h`, defined once in `status_led.cpp`; header-local `static const CRGB` duplicates the object per translation unit |
| Each pattern ends with a 1 s dark gap | Without it, blue R and the command reply run together; `MORSE_GROUP_GAP_MS` owns the separation |
| Buzzer polarity is `BUZZER_ACTIVE_HIGH 0` | `+` on 3V3, `-` on GPIO4: the pin sinks, so LOW sounds. Flipping it makes the buzzer sound continuously at boot and during faults |
| Latched faults mute the buzzer | A solid colour is a status, not an alarm; `buzzerMuted` is set in `update()` before any `show()` call |
| A missing buzzer is not a hardware fault | `BUZZER_ENABLED 0` compiles out the audio path, logs one report and keeps LED/MQTT running; only real self-check failures latch `FAULT_HARDWARE` |
| Playback state is written only by `update()` | `phase`, `cursor` and `phaseStart` belong to the loop task; a latch sets `queueResetPending` instead of writing them from a callback |
| `update()` takes `stateMutex` blocking | A timed take can fail under a callback, and the tick would then render a pattern over a latched fault |
| Command payloads stay in a fixed 65-byte buffer | A `String` on the MQTT task allocates per fragment and can grow without bound; the buffer trims in place and truncates |
| MQTT retry uses its own backoff | A broker throttling the client id accepts the handshake and drops it a moment later; a flat interval keeps the penalty alive, so the wait doubles 2 s → 60 s |
| No `sketch.yaml` | Profile mode restricts libraries to the official index, which does not carry espMqttClient; the build loses the header |
| Only the main loop writes the buzzer pin | `setBuzzer()` is called from `show()` on the loop task; MQTT callbacks stay enqueue-only |
| MQTT callbacks must not block | They run on the espMqttClient task and only enqueue and log |
| Latched faults outrank traffic patterns | Recovery traffic such as the republished `online` must still be visible, so clearing a fault keeps the queue |
| The command topic is not retained | Replaying `sos` after reconnect would blink at nobody; only `device/state` is retained |
| Wi-Fi backoff lives only in the retry loop | SDK auto-reconnect would bypass it; state must reset on every successful link |
| The last will payload must outlive the connection | `setWill()` stores the pointer, not a copy; `STATE_OFFLINE` is a literal in `config.h`, never a stack buffer |
| `device/state` carries exactly `online` and `offline` | The device publishes one, the broker publishes the other as the will; a subscriber that reads the topic once gets the truth without a heartbeat topic |
| The log file is synced at most once per `LOG_SYNC_INTERVAL_MS` | A LittleFS sync rewrites a whole block; per-line syncing paid 4 KB of flash per line |
| The radio starts only after the settle window | `BOOT_SETTLE_MS` (5 s) lets LittleFS, PSRAM, the LED driver and the SDK tasks finish; starting Wi-Fi earlier stalls the first association |
| NVS credentials are erased before the first `begin()` | A stored credential makes the driver auto-connect as the STA comes up, and the sketch's `connect()` is then ignored as "already connecting" |
| No second `begin()` while an attempt is open | The driver rejects the call and aborts the first attempt; the abort is what used to be reported as a connection failure |
| Only a failed attempt latches the network fault | A boot-time "disconnected" notification and an expired attempt window are not failures; latching them paints orange on a healthy boot |

## File map

- `poc-esp-morsecho.ino` — setup/loop, boot settle window, MQTT callbacks, command dispatch, Wi-Fi attempt state and MQTT reconnect state
- `status_led.h/.cpp` — WS2812 and buzzer state machine, Morse queue, fault latching and priority
- `config.h` — non-sensitive settings, `secrets.h` guard, topics, LED/buzzer GPIO, timing, log caps and sync interval, Wi-Fi settle/attempt/backoff, `WIFI_POWER_SAVE`
- `ca_cert.h` — DigiCert Global Root G2 PEM
- `log.h/.cpp` — serial + LittleFS dual write, FIFO rotation, persistent file handle with a 1 s sync, deferred ring, mutex
- `secrets.example.h` — credential template; copy to `secrets.h` and fill in
- `README.md` — user-facing documentation; `AGENTS.md` — this file; `LICENSE` — AGPL-3.0

## Build and verification

```shell
cp secrets.example.h secrets.h   # fill in Wi-Fi and MQTT credentials
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
arduino-cli monitor -p COM3 -c 115200
```

End-to-end criteria: a cold boot logs `[boot] settling 5000 ms before Wi-Fi start`, then `[wifi] status=6 (disconnected)`, `associated`, `connected`, and reaches retained `online` about 12 s after power-on with no retry line and no fault colour; `device/state` is retained QoS 1 `online`, and turns retained `offline` within about 22 s of losing power (broker keepalive) before returning to `online` on the next boot; `sos`, `livez` and any unknown payload produce blue R, a 1 s dark gap, then red SOS, green R or white HH, followed by another 1 s gap — with the buzzer sounding on every lit edge and silent in every gap; network fault is solid orange, business fault yellow, hardware fault red, all three completely silent. With the AP absent, logs show `[wifi] status=1 (no ssid)` and `[wifi] reconnect attempt=N wait=... ms` with waits 2000, 4000, 8000 ... capped at 60000, followed by `[wifi] retry loop ended after N attempt(s)` on recovery.

## Open issues

Known defects and risks that were found but deliberately not fixed. Each entry carries the evidence and the shape of the fix, so the next person starts from what is known instead of rediscovering it.

| # | Issue | Where | What it looks like | Fix |
| --- | --- | --- | --- | --- |
| 1 | ~~`connect()` and `loop()` run on different tasks~~ | `.ino:12` | **Resolved 2026-11-29.** The client is now constructed as `espMqttClientSecure mqttClient(1, 0)`: the library starts its own task on core 0 at priority 1, self-suspends while disconnected and is resumed by `connect()`. The manual `mqttLoopTask` and `xTaskCreatePinnedToCore` are gone. Verified on device: connect, subscribe ACK, retained publish ACK and incoming message all work. Note `_state` is `std::atomic<State>` (`MqttClient.h:115`), so the original "undefined behaviour" framing was imprecise — the change removes an unnecessary custom task rather than a confirmed crash. | None. |
| 2 | ~~Cross-task flags have no `volatile`~~ | `.ino:19-20` | **Resolved 2026-11-29.** `reconnectMqtt` and `lastReconnect` are now `std::atomic<bool>` / `std::atomic<uint32_t>` with explicit `load()`/`store()` at every access. Atomics were chosen over `volatile`: the latter only suppresses compiler hoisting, while C++ atomics are lock-free for these types on ESP32 and give defined ordering. Verified on device: Wi-Fi reconnected, MQTT reconnected, state republished. | None. |
| 3 | ~~LittleFS writes from the Wi-Fi event task~~ | `log.h/.cpp`, `.ino` callbacks | **Resolved 2026-11-29.** `DeviceLog::defer()` formats into a 16-slot × 256-byte ring under a dedicated mutex; `flush()` called from `loop()` drains it through `write()`, which owns the LittleFS mutex. All MQTT and Wi-Fi callbacks plus the LED enqueue helpers now defer, so no callback task performs file IO. Verified on device: full connect/subscribe/publish/command log sequence appears in order. Cost: ~4 KB static RAM. | None. |
| 4 | ~~A full Morse queue drops patterns silently~~ | `status_led.h/.cpp`, `.ino` | **Resolved 2026-11-29.** `enqueue` increments `droppedJobs` under `stateMutex`; `StatusLed::takeDroppedJobs()` drains it from `loop()`, which logs the count without any callback doing file IO. A 20-command burst reported `[led] Morse queue full, dropped=33 pattern(s)` (the burst plus retained `livez` each enqueue two patterns). The burst also exposed the same blind spot in the issue-3 deferred log ring: `DeviceLog::defer()` now counts overflow and `flush()` reports it — observed `[log] deferred queue full, dropped=63 line(s)`. Both counters reset after draining. | None. |
| 5 | ~~The fault-clear change is not build-verified~~ | `.ino:87-91` | **Resolved 2026-11-29.** Build succeeded at 1143147 bytes flash / 52096 bytes RAM. With the AP up, a temporary boot hook latched `FAULT_BUSINESS`; the log showed `[led] fault business latched` at boot and `[led] fault business cleared` immediately after `[mqtt] connected`. Hook removed, clean firmware rebuilt and reflashed. | None. |

All five issues are now closed; the table is kept as a record of what was found and how each was resolved. The missing last will was closed in journey item 16, after the POC scope decision was reversed.

## Optimisation backlog

Ranked by expected gain against risk. None of these is required for correctness; each was considered and left undone deliberately.

| Candidate | Expected gain | Why it is not done |
| --- | --- | --- |
| Sync the log file less often than once per second | Fewer 4 KB block rewrites while the file is under one block | One second is the amount of log a power cut can cost; every line is already batched into one sync. Stretching it trades post-mortem detail for flash wear the POC does not feel |
| Move the 1.5 s boot self-test off the critical path | Cuts time-to-first-publish by ~1.5 s | `StatusLed::begin()` must create `stateMutex` before the Wi-Fi callback can latch a fault, and the blink loop is the simplest way to prove the LED path. Reordering `WiFi.begin()` ahead of it would let a fault latch find a null mutex |
| Shorter loop tick (10 ms → 5 ms) | Finer Morse edges | The schedule is now absolute, so a shorter tick buys precision only, at twice the wakeups. 10 ms on a 200 ms unit is 5 % and inaudible |
| Size the deferred-log ring from measured traffic | Fewer `dropped=63` events under a burst | 16 slots is a guess. The counter now reports every overflow, so the next step is to size it from that data rather than enlarge it blind |
| Right-size `DEFER_CAPACITY × 256 B` (4 KB static) | Frees RAM | 4 KB is 0.7 % of the 271 KB free; not worth a change without a RAM pressure reason |

## Not implemented

- Device logs have no remote read path; they are available on serial or by reading the filesystem. Deliberate: this is a POC, and a log retrieval topic would need authentication, paging and flow control to be worth shipping.
