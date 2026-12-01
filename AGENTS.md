# AGENTS.md — poc-esp-morsecho project history

For anyone picking up this repository: README describes the current behaviour; this file records **why the code looks the way it does** and which failures have already been diagnosed, so the same ground is not covered twice. It records only settled decisions — open work and environment notes live in `.agents/memories/MEMORY.md`.

## Scope

An ESP32-S3 board announces itself over MQTT/TLS and acknowledges commands by blinking Morse code on its onboard WS2812. No display, no extra wiring. The POC answers one question: can a headless device be reached and acknowledged through the broker the site already runs, before anyone designs a panel or ships an app?

The repository name follows the same `poc-<hardware>-<capability>` pattern as `kamaslau/poc-raspi-pca9685-barrier-gate`. It is shorter and more searchable than the earlier candidates, and "morsecho" conveys morse + echo.

## Journey

Items 1-15 keep one paragraph each: the decision and the failure that forced it. Items 16 onwards keep the full detail, including measurements, because they are the rounds a new contributor is most likely to re-litigate.

1. **Hardware discovery.** Attached over USB, enumerating as `VID 303A:PID 1001` (native USB Serial/JTAG, COM3); a QFN56 module with 8 MB PSRAM and 16 MB flash (rev v0.2). The onboard LED was assumed to be a plain GPIO2 part — it is a WS2812 on GPIO48, which is why `digitalWrite` produced nothing.

2. **First firmware and MQTT choice.** The requirement was TLS on 8883, a retained QoS 1 `device/state = online`, and `sos` on `system/command`. `PubSubClient` publishes at QoS 0 only, so `espMqttClient` replaced it (it runs its network loop in a dedicated FreeRTOS task). CA is `DigiCert Global Root G2`; verification is never skipped. Port 8084 is WebSocket and unused.

3. **Toolchain and flashing.** `esptool` had to be installed; the ESP32 core archive kept arriving truncated until it was pre-downloaded through a mirror and size-checked. `EspMQTTClient` was installed by mistake and replaced. Silent serial output was a missing `CDCOnBoot=cdc`; stale bootloader/partition data needed a full flash of bootloader, partition table and app.

4. **Network onboarding.** A 5 GHz SSID cannot be joined by this 2.4 GHz radio. The client id was initially all zeros because `WiFi.macAddress()` was read before radio init; it now derives from `ESP.getEfuseMac()` (`esp32s3-xxxxxx`).

5. **LED and command expansion.** After "sos sent but no blink" the LED type was corrected to FastLED/RMT on GPIO48. `livez` was added for Morse R, and replies moved from white to red for `sos` and green for `livez`, with FastLED handling the WS2812 GRB order.

6. **README and device logs.** README was rewritten to the house style. Serial output mirrors to 8 KB LittleFS files, at most 8 (64 KB cap), FIFO deletion, behind a mutex. The first rotation pruned before creating the new file and left 9 files (65645 B); pruning to `LOG_MAX_FILES - 1` made a 1200-line stress test settle at `files=8 total=64980`.

7. **Traffic signals and faults.** Every publish queues blue AR, every received message blue R before the reply. Faults latch solid — hardware red, business yellow, network orange, priority in that order. Latching drops the queue, clearing keeps it so recovery traffic stays visible. The core default `PSRAM=disabled` makes `psramFound()` fail and latches a red fault that masks every pattern, so builds must pass `PSRAM=opi`.

8. **Unknown-command reply.** Unknown payloads queue white HH after the universal blue R, and do not latch yellow: a typo is not a fault. The Morse space semantics were corrected — one space is a 1-unit element gap, two are a 3-unit letter gap.

9. **Wi-Fi backoff.** SDK auto-reconnect was disabled so the sketch owns `WiFi.begin()`: 2 s before the first attempt, doubling after each failure. The state is private to the retry loop and torn down on success, so the next outage starts at 2 s instead of inheriting a long delay.

10. **Command topic boundary.** `system/command` stays the command topic and `device/state` stays publish-only. A blinking red SOS is distinct from the solid red hardware fault, which still outranks every pattern.

11. **Inter-group gap.** Each pattern ends with a 1 s dark gap (`MORSE_GROUP_GAP_MS`) by extending the final off period rather than adding a phase, so the pause is exactly 1 s from last blink to next group. Latching a fault still resets the player immediately.

12. **Code-quality pass.** Morse strings and command colours are `extern` in the header with one definition in `status_led.cpp` — header-local `static const CRGB` made a copy per translation unit. Unused diagnostics and a task handle were removed, duplicate blue constants merged, and backoff/log-capacity/reconnect literals centralised.

13. **Active buzzer on GPIO4.** Bench-tested on 3V3/GND, then wired with `+` on 3V3 and `-` on GPIO4: the pin sinks, so LOW sounds (`BUZZER_ACTIVE_HIGH 0`). A passive buzzer was rejected — Morse varies duration, not pitch, so a fixed-tone device needs one GPIO and no PWM. Sound is hooked into `show()`, the single exit point for LED transitions, so both follow the same edges including the 1 s gap; `update()` sets `buzzerMuted` from the fault mask before rendering, so a latched colour is silent. The self-test beeps with its three white blinks.

14. **Buzzer unavailability is non-fatal.** A one-wire active buzzer cannot be probed, so `BUZZER_ENABLED` in `config.h` declares whether it is fitted. With 0 the audio path compiles out, one `[buzzer] unavailable ... LED-only, continuing` line is logged and the self-check reports `buzzer=0`; LED and MQTT continue with no hardware fault and no abort. Reporting stays on the serial log, not in `device/state`.

15. **Hardening pass.** The toolchain was already at the newest stable releases (1.6.0 / 4.0.0 / 3.10.10 / 1.7.3), so the round went into defects. A `sketch.yaml` was written and removed: profile mode resolves libraries only from the official index, which lacks espMqttClient, and the build stopped at `fatal error: espMqttClient.h`. Five defects fixed: `setFault()` wrote playback state from the MQTT task (now `queueResetPending`, applied by `update()`); `update()` took `stateMutex` with a timeout (now `portMAX_DELAY`, since a failed take paints traffic over a fault); the command payload was a `String` (now a 65-byte buffer with in-place trim); the AR blink fired on a failed `publish()` (now only on a packet id); and the Morse clock re-read `millis()` per element (now nominal durations). MQTT gained the same doubling backoff after a client-id takeover produced a flat 5 s loop the broker punished; disconnect reasons now log by name, and modem sleep is off (`WIFI_POWER_SAVE 0`).

16. **Last will, orphan dependency, log handle.** Three follow-ups from the previous round. (a) **MQTT last will.** `setWill(TOPIC_STATE, 1, true, STATE_OFFLINE)` is registered in `setup()`, so the broker publishes a retained `offline` whenever the connection ends without a DISCONNECT, and the next boot republishes `online`. The payload must be a string literal or any other permanently live buffer: `espMqttClient` stores the pointer, not a copy (`MqttClientSetup.h:45`). Verified on device by halting the app in the ROM downloader for 40 s: retained `online` at 8 s, will delivered at 16.2 s (keepalive expiry), retained `offline` at 30 s and still `offline` at 40 s, then retained `online` 6 s after `esptool run`. A plain reset shows `offline` and `online` 70 ms apart because session takeover publishes the old connection's will at the new CONNECT — that is the broker, not the firmware, and it is why the halt test is the meaningful one. (b) **`PubSubClient` 2.8 removed.** It was the first client tried and rejects QoS 1 publishes; nothing in the repository referenced it, so it was only occupying the library directory. `arduino-cli lib uninstall PubSubClient` left `Async TCP`, `espMqttClient` and `FastLED`, and the sketch rebuilt to the same 1144467 bytes. (c) **Log handle reuse.** `DeviceLog` now keeps the active `File` open and syncs it at most once per `LOG_SYNC_INTERVAL_MS` (1 s) instead of opening, writing and closing per line; `fileName()` formats into a fixed buffer so rotation allocates nothing. A short write closes the handle so the next line reopens. Verified after erasing the partition: 160 commands produced 122 command lines across one rotation (two files), no malformed lines, no `[log] short write` and no open failures. Reading the partition back also shows what the old code paid: LittleFS rewrites a whole block per sync, so a raw scan of the image finds 22 copies of the boot header — one per sync while the file was still under 4 KB, versus one per line before.

17. **A quiet boot.** The cold-boot log used to read as a failure — `status=6`, `[wifi] disconnected`, `[led] fault network latched`, then `reconnect attempt=1` — although the link came up a second later. Three causes. (a) The radio started in the first instructions after the self-check, racing LittleFS, PSRAM, the LED driver and the SDK's own tasks; `setup()` now waits `BOOT_SETTLE_MS` (5 s) and logs `[boot] settling 5000 ms before Wi-Fi start`. (b) The credential copy in NVS made the driver start its own connection the instant the STA came up, so the sketch's `WiFi.begin()` was treated as "already connecting" and did nothing; `WiFi.disconnect(true, true)` before the first `begin()` erases it. Before the erase, 2 of 3 cold boots stalled for the whole 6 s window; after it, 4 of 4 associated on the first attempt. (c) The retry loop issued a second `begin()` 2 s into an attempt, which the driver rejects ("sta is connecting, cannot set config") and which aborts the first attempt — the old 2 s cadence hid the stall and then reported the abort as a failure. Attempts now have explicit state: `beginWifiAttempt()` sets `wifiAttemptOpen`, `updateWifiAttemptState()` closes it on a link, on a terminal status (no SSID / connect failed / connection lost) or after `WIFI_ATTEMPT_TIMEOUT_MS` (6 s), and no retry is issued while it is open. A failed attempt latches orange; an expired window and a boot-time "disconnected" notification do not, because neither is a fault. Status lines now carry names (`status=6 (disconnected)`). Verified: 4/4 cold boots clean, retained `online` about 12 s after power-on, `regress.mjs` 6/6, and the last will still fires (app halted → `offline` at 22 s, retained; reboot → `online`).

18. **A missing AP is a retry, not a wait.** With the AP off, the retry loop did run, but the wait climbed 2 → 4 → 8 → 16 → 32 → 60 s, so the device could sit idle for a minute after the AP returned, and every attempt was invisible: `begin()` was followed immediately by a status read that still held the previous attempt's verdict, closing the attempt in the same tick it was issued. Measured with `WIFI_SSID` pointed at a non-existent name: attempts at +2 s, +6 s, +14 s, +30 s, +62 s, with only `status=1 (no ssid)` between them. Two changes. (a) The ceiling now depends on the failure: `no ssid` caps at `WIFI_NO_AP_RETRY_MAX_MS` (8 s), because an attempt costs one scan and the AP is not a busy counterpart to back away from; any other failure keeps `WIFI_RETRY_MAX_MS` (60 s). (b) A terminal status is believed only after `WIFI_SCAN_GRACE_MS` (3 s), so each attempt owns a real scan window and logs its own outcome, `[wifi] attempt failed: no ssid, next in 8000 ms`; the wait is anchored at the failure rather than at `begin()`, so a scan that outlasts the next wait cannot make the retry fire immediately. Verified with the bogus SSID: failed at +13.4 s, then attempts at +17.4, +28.6, +39.7, +50.8 s — 4 s, then 8 s ceiling, each preceded by its own `attempt failed` line, orange latched once. Recovery verified separately by a temporary `drop` command that called `WiFi.disconnect()`: drop at +22.09 s, `attempt=1` in the same tick, associated at +22.32 s, IP at +23.86 s, MQTT reconnected and retained `online` republished at +24.42 s, `[led] fault network cleared`, `[wifi] retry loop ended after 1 attempt(s)`. Hook removed and the clean build reflashed (1145235 bytes).

19. **Performance, structure, defects.** Three passes in one round. (a) **Idle cost.** `loop()` ticks every 10 ms, and three calls in it took a lock unconditionally: `flush()` drained an empty ring, `update()` re-read unchanged playback state, and `takeDroppedJobs()` read a counter under the LED lock. All three now check a lock-free signal first — an atomically counted pending line, a `dirty` bit set by `enqueue()` and `setFault()`, and an `exchange(0)` on the drop counter — so an idle device takes no lock at all. (b) **One sync owner.** `write()` used to sync the log itself once a second, duplicating `syncIfDue()`; removing that leaves a single place that decides when a flash block is rewritten, so a burst of lines pays one commit per second instead of one per write boundary. (c) **Serial could stall the loop.** With a host holding the port and not reading, the core's CDC write waits up to 20 × 100 ms before returning a short write; `Serial.setTxTimeoutMs(0)` makes it drop bytes instead, because the file is the authoritative copy and a two-second stall lengthens Morse elements and retry waits alike. (d) **Structure.** The Wi-Fi state machine and the MQTT session moved into `wifi_link` and `mqtt_link`, the doubling arithmetic into `backoff.h`; the sketch keeps boot order, hook wiring and command policy, and no longer hides 300 lines of transport between `setup()` and `loop()`. (e) **Defects found while moving them.** `setFault()` reset the Morse queue on *every* latch notification, so a failing connect attempt that re-sent the network fault every few seconds discarded the recovery traffic queued since the first one — only a new latch does now. `onWiFiEvent` allocated an `IPAddress::toString()` per connect on the event task, against this file's own no-allocation rule. A payload longer than the command buffer was truncated and then matched by prefix, so `sos` followed by 60 spaces answered `sos`; truncation is now flagged and answered with HH. Verified: 1145727 B flash / 56304 B RAM (`BUZZER_ENABLED=0`: 1145675 B), no warning in the project sources, 2/2 cold boots clean at 12.6 s to `publish acknowledged`, `regress.mjs` 6/6 including the oversized payload, will online → offline at 22.6 s → online, a 160-command burst producing 168 command lines with 0 malformed, 0 short writes and 0 deferred drops, and the AP-absent cadence unchanged at 4 s then the 8 s ceiling with one orange latch.

20. **The boot self-test moved into the settle window.** It used to be a blocking loop — three `show(); delay(250); show(); delay(250)` pairs inside `StatusLed::begin()` — so 1.5 s of the critical path bought nothing but a blink, and it ran *before* the 5 s settle window instead of during it. The self-test is now a queued pattern (`. . .`, three white blinks) played by the ordinary playback engine, and `setup()` renders it from the settle wait itself: `settleBeforeRadio()` loops `DeviceLog::flush()` + `StatusLed::update()` until `BOOT_SETTLE_MS` expires. Two invariants survive. (a) `stateMutex` is still created before the radio, so an event-task callback cannot find it null. (b) A latched hardware fault still wins: the self-test is queued only when the self-check passed, and a latch would reset the queue anyway. The pattern runs through `enqueue()`/`update()`, so the boot check now covers the mutex, the queue and the buzzer gate as well as the RMT output, and it ends in the usual 1 s dark gap. Side effect worth keeping: flushing inside the wait commits the boot lines during the settle, so a board that wedges there still has a log that says what it was doing — before, those lines only reached flash after `loop()` started. Verified with a reset-edge serial capture: `[led] self-test queued` and `settling` now appear at +1.7 s instead of +3.3 s on the same harness, and `publish acknowledged` lands at 10.7-11.4 s instead of 12.7 s; three of four cold boots were clean, the fourth hit the documented first-association stall and recovered on attempt 1 (17.5 s). `regress.mjs` 6/6, five command replies logged with 0 queue-full and 0 fault lines, build 1145811 B / 56304 B RAM.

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
| `StatusLed::begin()` stays non-blocking | The mutex has to exist before a Wi-Fi callback can latch a fault, but the self-test does not have to run there: it is queued and rendered by `settleBeforeRadio()`. A `delay()` loop in `begin()` puts 1.5 s back on the critical path |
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
| The backoff ceiling depends on the failure | An absent AP (`no ssid`) caps at 8 s so the device notices the AP returning; a present AP that refuses is backed off to 60 s, since hammering it does not help |
| A terminal status is believed only after `WIFI_SCAN_GRACE_MS` | The driver keeps the previous verdict until it has a new one, so an early read closes the attempt before it ran and the log cannot say what happened |
| The backoff wait is anchored at the failure | Anchoring at `begin()` lets a 3 s scan outlast the next 2 s wait, and the retry fires with no wait at all |
| One owner per retry schedule | `backoff.h` doubles, clamps and returns the wait in one call; a second copy of that arithmetic is how the Wi-Fi and MQTT cadences drift apart |
| One owner per flash commit | `flush()` is the only caller of the log file's `flush()`; syncing inside `write()` as well paid a block rewrite per line and made the write amplification depend on the call site |
| Callbacks never allocate | The IP is formatted into a stack buffer and commands accumulate in a fixed 64-byte array; one `String` per event fragments a heap that has to survive weeks of uptime |
| A path that runs 100×/s checks a lock-free flag first | `loop()` ticks every 10 ms; an unconditional lock per tick is 300 round trips a second on an idle device, and the flag is what makes "idle" cost nothing |
| Serial output is best-effort, the file is not | The USB CDC write blocks up to 20 × 100 ms when a host stops reading; the TX timeout is 0 so a log line can never stretch a Morse element. Dropped serial bytes are acceptable, dropped file lines are not |
| A truncated command is not a command | A payload over 64 bytes is answered with HH; matching its prefix would let `sos` followed by 60 spaces be accepted as `sos` |
| A repeated latch does not clear the queue | Only a *new* latch drops pending patterns; a failed connect attempt re-sends the current fault every few seconds and would otherwise discard the recovery traffic |

## File map

- `poc-esp-morsecho.ino` — boot order, hook wiring, command policy: what `sos`, `livez` and an unknown payload mean
- `wifi_link.h/.cpp` — association attempts, status transitions, Wi-Fi backoff and the unavailable callback
- `mqtt_link.h/.cpp` — TLS session, last will, subscribe + `online` announce, command accumulation and trimming, MQTT backoff
- `backoff.h` — the doubling schedule both links share: base, ceiling per failure, clamp
- `status_led.h/.cpp` — WS2812 and buzzer state machine, Morse queue, fault latching and priority
- `config.h` — non-sensitive settings, `secrets.h` guard, topics, LED/buzzer GPIO, timing, log caps and sync interval, Wi-Fi settle/attempt/backoff, `WIFI_POWER_SAVE`
- `ca_cert.h` — DigiCert Global Root G2 PEM
- `log.h/.cpp` — serial + LittleFS dual write, FIFO rotation, persistent file handle with a 1 s sync, deferred ring, mutex
- `secrets.example.h` — credential template; copy to `secrets.h` and fill in
- `README.md` — user-facing documentation; `AGENTS.md` — this file; `LICENSE` — AGPL-3.0
- `.agents/memories/MEMORY.md` — project memory: build/flash commands, device facts, invariants, open work, work log

## Build and verification

```shell
cp secrets.example.h secrets.h   # fill in Wi-Fi and MQTT credentials
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
arduino-cli monitor -p COM3 -c 115200
```

End-to-end criteria: a cold boot logs `[led] self-test queued: three white blinks`, then `[boot] settling 5000 ms before Wi-Fi start` (the blinks play inside that window), then `[wifi] status=6 (disconnected)`, `associated`, `connected`, and reaches retained `online` about 11 s after power-on with no retry line and no fault colour; `device/state` is retained QoS 1 `online`, and turns retained `offline` within about 22 s of losing power (broker keepalive) before returning to `online` on the next boot; `sos`, `livez` and any unknown payload produce blue R, a 1 s dark gap, then red SOS, green R or white HH, followed by another 1 s gap — with the buzzer sounding on every lit edge and silent in every gap; network fault is solid orange, business fault yellow, hardware fault red, all three completely silent. With the AP absent, logs show `[wifi] status=1 (no ssid)`, `[wifi] attempt failed: no ssid, next in 4000 ms` then `8000 ms` (the `no ssid` ceiling), and `[wifi] reconnect attempt=N wait=... ms` between them, followed by a link and `[wifi] retry loop ended after N attempt(s)` within about ten seconds of the AP returning; a failure against a present AP climbs to 60000 instead.

## Optimisation backlog

Ranked by expected gain against risk. None of these is required for correctness; each was considered and left undone deliberately.

| Candidate | Expected gain | Why it is not done |
| --- | --- | --- |
| Sync the log file less often than once per second | Fewer 4 KB block rewrites while the file is under one block | One second is the amount of log a power cut can cost; every line is already batched into one sync. Stretching it trades post-mortem detail for flash wear the POC does not feel |
| Shorter loop tick (10 ms → 5 ms) | Finer Morse edges | The schedule is now absolute, so a shorter tick buys precision only, at twice the wakeups. 10 ms on a 200 ms unit is 5 % and inaudible |
| Size the deferred-log ring from measured traffic | Fewer `dropped=63` events under a burst | 16 slots is a guess. The counter now reports every overflow, so the next step is to size it from that data rather than enlarge it blind |
| Right-size `DEFER_CAPACITY × 256 B` (4 KB static) | Frees RAM | 4 KB is 0.7 % of the 271 KB free; not worth a change without a RAM pressure reason |
| Replace the 10 ms `delay()` with a notification-driven wait | Removes ~100 wakeups/s while idle | Playback needs a tick anyway, and the lock-free fast paths make an idle tick a few pointer reads. Adding an event group to save them would cost more code than it saves cycles |

## Not implemented

- Device logs have no remote read path; they are available on serial or by reading the filesystem. Deliberate: this is a POC, and a log retrieval topic would need authentication, paging and flow control to be worth shipping.
