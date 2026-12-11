# Memory — poc-esp-morsecho

Single memory file for this repository: stable facts first, then the work log. Design reasoning lives in `AGENTS.md`, user-facing behaviour in `README.md`. Open work is tracked here rather than in the documents.

## Repository

- Code: `C:\Users\kamas\Apps\poc-esp-morsecho`, branch `main`; remote `git@github.com:kamaslau/poc-esp-morsecho.git` (public). HEAD was `4c8d491` when this round started; `git log -1` is authoritative.
- Commits stay local unless the user asks to push; `origin/main` deliberately lags behind.
- `README.md` = behaviour, usage, verification. `AGENTS.md` = why (journey, constraints, file map, optimisation backlog, not implemented). Any behaviour change updates both.
- Layout: `poc-esp-morsecho.ino` (boot order, hooks, command policy) · `wifi_link` (attempt state machine) · `mqtt_link` (session, will, announce, parsing) · `backoff.h` (shared schedule) · `status_led` · `log`.

## Build and flash

- CLI: `C:/Users/kamas/AppData/Local/arduino-cli/arduino-cli.exe`; FQBN `esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi`.
- `compile ... --build-path C:/Users/kamas/AppData/Local/Temp/esp-build-wifi .`, then `upload -p COM3` **with the same build path**; a fresh path costs 10+ minutes.
- Buzzerless build: add `--build-property "compiler.cpp.extra_flags=-DBUZZER_ENABLED=0"` and a second build path (`esp-build-wifi-nobuz`).
- `monitor` takes the baud rate as `-c 115200` (`-b` means FQBN).
- Serial capture: `arduino-cli monitor` exits when stdout is not a TTY, so use `serialport` from `C:/Users/kamas/AppData/Local/Temp/mqtt-test/` (`boot-timeline.mjs`, `regress.mjs`, `lwt3.mjs`, `rotation.mjs`, `drop-test.mjs`).
- esptool: `C:/Users/kamas/AppData/Local/Arduino15/packages/esp32/tools/esptool_py/5.3.1/esptool.exe`.

## Toolchain (newest stable, checked 2026-11-29)

arduino-cli 1.6.0 · esp32:esp32 4.0.0 · FastLED 3.10.10 · espMqttClient 1.7.3 · Async TCP 3.6.1. No `sketch.yaml`: profile mode cannot resolve espMqttClient.

## Device

ESP32-S3 N16R8, native USB CDC (COM3, `VID 303A:PID 1001`). WS2812 on GPIO48 via FastLED/RMT. Optional active buzzer: `+` 3V3, `-` GPIO4, so LOW sounds (`BUZZER_ACTIVE_HIGH 0`). 2.4 GHz WPA2/WPA3-Personal; 5 GHz is unsupported. MQTT over TLS on 8883, CA = DigiCert Global Root G2, verification never skipped.

## Invariants

- `device/state` is retained QoS 1: `online` from the device, `offline` from the broker as the last will (payload must outlive the connection; espMqttClient stores the pointer).
- `system/command` is not retained; an unknown payload answers white HH and is not a fault.
- Fault priority hardware > business > network; latched faults are silent; latching drops the Morse queue, clearing keeps recovery traffic.
- Playback state is written only by `update()`; callbacks set `queueResetPending` or enqueue; `stateMutex` is taken with `portMAX_DELAY`. `update()` clears `dirty` only while holding the mutex and only when the queue is drained, so a job enqueued during playback survives to the Idle tick after it.
- Boot order: `StatusLed::begin()` is non-blocking (driver + mutex + known-off frame only). The three white blinks are a queued `. . .` pattern that `settleBeforeRadio()` renders while it waits `BOOT_SETTLE_MS`, so the self-test costs nothing on the critical path; the wait also flushes the log, so the boot lines are on flash before the radio starts. The self-test is queued only when the self-check passed, and a hardware latch would drop it anyway.
- No callback touches LittleFS: `DeviceLog::defer()` then `flush()` from `loop()`. Command payloads live in a fixed 65-byte buffer with in-place trim; a payload longer than that is answered with HH rather than matched by prefix.
- No callback allocates. The Wi-Fi up log formats the IP into a 16-byte stack buffer.
- `loop()` runs every 10 ms and must stay cheap when idle: `flush()`, `StatusLed::update()` and `takeDroppedJobs()` check an atomic first (pending line count, `dirty` bit, `exchange(0)`), so an idle tick takes no lock.
- One owner per schedule (`backoff.h` doubles and clamps) and per flash commit (`syncIfDue()` only, called from `flush()`).
- Serial output is best-effort: `Serial.setTxTimeoutMs(0)` under `ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE`, because the CDC write blocks up to 20 × 100 ms when a host stops reading. The LittleFS copy is the authoritative one.
- Wi-Fi: settle window `BOOT_SETTLE_MS` 5 s, NVS credentials erased before the first `begin()`, SDK auto-reconnect off, one attempt at a time (closes on a link, a terminal status after `WIFI_SCAN_GRACE_MS` 3 s, or a 6 s window). `secrets.h` supplies 1-8 `{ssid, password, priority}` candidates; `wifi_link` tries them by descending priority and falls through immediately on a terminal failure. The backoff starts only after a whole round fails: doubles from 2 s, 8 s ceiling when every candidate was absent, 60 s when any candidate was present but rejected the link.
- MQTT: doubling backoff 2 s → 60 s, reset on a connection or a fresh link. `wifi_link` reports "unavailable" (failed attempt or dropped link); the sketch maps that to `FAULT_NETWORK`.

## Open work

- **Intermittent first-association stall** (`poc-esp-morsecho.ino`, attempt state machine). About one cold boot in eight (reproduced once in four boots on 2026-12-01): `status=6 (disconnected)` right after the settle window, no `associated` for the whole 6 s window, then `attempt failed: no link within the window, next in 4000 ms`, and the next attempt connects normally (that boot reached `publish acknowledged` at 17.5 s instead of ~11 s). The NVS credential erase made it rarer, not impossible, so that theory was incomplete. Harmless now that the window expires and retries, but the first boot after power-on can take ~8 s longer. Next step: log `WiFi.disconnectReason()` per attempt; if the driver reports nothing, try an explicit `WiFi.scanNetworks()` before `begin()`.
- **Optimisation candidates** are ranked in `AGENTS.md` under `## Optimisation backlog` (log sync cadence, loop tick, deferred-ring sizing, ring capacity). Read that table before proposing performance work; each row records why it was deliberately left undone.
- **Playback assertions belong in the harness.** `regress.mjs` must assert `[led] play <code>` lines, not `[led] queued ...`: the latter is emitted at enqueue time and passed 6/6 while the reply patterns were stranded in the queue. The firmware now logs a play line at the dequeue/start stage so a host can verify the output engine was actually reached.

## Pitfalls

- A Node probe whose `setTimeout` is never cleared prints a stale "none" line later and reads like a wrong result; `lwt3.mjs` clears its timer.
- A raw LittleFS dump contains every historical block (copy-on-write), so repeated boot strings in it are snapshots, not reboots.
- USB-JTAG bridge: DTR drives GPIO0 (`false` = download mode), RTS drives EN, so a normal reset is DTR=true with an RTS pulse. Driving those lines from `node-serialport` did not reset the board (no bytes after the pulse, in either polarity), so use esptool `run` for a reset and accept that the first boot lines can be missed.
- `arduino-cli` writes to `C:\tmp` when a `/tmp` path is passed through the Bash tool; use explicit `C:/Users/kamas/AppData/Local/Temp/...`.
- Python is only available as the `py -3` launcher; a script rewriting a file must write `newline='\n'` with `encoding='utf-8'` or it converts the whole file to CRLF.
- A retained `livez` on `system/command` replays on every reconnect; clear it with an empty retained publish before a clean test run.
- `arduino-cli compile` skips unchanged sources, so `--warnings all` reports nothing for them; `touch *.ino *.cpp *.h` first. `--clean` on this project takes over ten minutes and gets killed, so never use it to force a warning pass.
- The `%TEMP%/mqtt-test` harness loses its pnpm links when the temp tree is pruned (`Cannot find module ... debug`). Repair with `pnpm install --force --config.strict-dep-builds=false`; without that flag pnpm 12 aborts on `ERR_PNPM_IGNORED_BUILDS` for `@serialport/bindings-cpp`, and the prebuilt binding still works.

## Work log

Newest last. Measurements are kept where they explain a decision; superseded build sizes are dropped.

### 2026-11-28

- Buzzer entered the build matrix: `BUZZER_ENABLED=1` 1143139 B flash / 52096 B RAM, `=0` 1143107 / 52080. Flashed the enabled build; boot logged `selfcheck log=1 psram=1 led=1 buzzer=1`.

### 2026-11-29

- Verified `c0b7a86`: retained QoS 1 `device/state=online` from Node; `sos`, `livez` and an unknown payload produced blue R then red SOS, green R, white HH. Closed the fault-clear issue with a temporary boot hook (`FAULT_BUSINESS` cleared right after `[mqtt] connected`); hook removed.
- MQTT harness in `%TEMP%/mqtt-test` (pnpm `mqtt` + `serialport`, CA exported to `ca.pem`, `secrets.h` parsed but never printed).
- Client-id takeover: one takeover recovers on attempt 1; three in 10 s left a flat 5 s reconnect loop — broker throttling, not a firmware deadlock. That is why MQTT got the doubling backoff.
- Hardening pass, 1144115 B / 56256 B RAM: six command paths verified; the 20-command burst reported `dropped=33` patterns and `dropped=63` lines, unchanged from the original.
- Last will: app halted in the ROM downloader for 40 s → will at 16.2 s (keepalive expiry), retained `offline` at 30 s and 40 s, `online` 6 s after `esptool run`. A plain reset shows `offline`/`online` 70 ms apart because session takeover publishes the old connection's will.
- Log handle reuse: after `erase-region 0x290000 0x160000`, 160 commands produced 122 command lines across one rotation, no malformed lines, no short writes. A raw dump holds one boot header per sync (22 while the file was under 4 KB) — what per-line syncing used to cost.
- Boot settle: 6/6 clean cold boots after erasing the NVS credentials before the first `begin()`; before the erase 2 of 3 stalled for the full window.
- AP-absent round: `WIFI_SSID` temporarily set to `absent-ap-probe` (`secrets.h` restored afterwards). Failures log `attempt failed: no ssid, next in 4000/8000 ms`; the cycle settles at ~11 s (3 s scan + 8 s ceiling). Recovery proven with a temporary `drop` command: drop → `attempt=1` → IP → retained `online` in ~2.4 s.
- Docs tidy (`1e6a170`): README gained a `Runtime behaviour` section so Usage is only credentials/toolchain/build/flash; the will window is stated as 12–22 s; AGENTS journey items 1–15 condensed.

### 2026-12-01

- Project memory moved from the WorkBuddy workspace into `.agents/memories/MEMORY.md` and merged into this single file; the `## Open issues` ledger was removed from `AGENTS.md` because five of its six rows were closed and duplicated journey items 15–18. The one live defect moved to *Open work* above.
- Global optimisation round, three passes. Performance: lock-free fast paths for `flush()`, `StatusLed::update()` and `takeDroppedJobs()`; the inline sync inside `DeviceLog::write()` removed so `syncIfDue()` is the only commit owner; `Serial.setTxTimeoutMs(0)` so a host that stops reading cannot block the loop (core waits up to 20 × 100 ms). Structure: `backoff.h`, `wifi_link.{h,cpp}`, `mqtt_link.{h,cpp}` extracted; the sketch is ~170 lines of boot order, hooks and command policy. Defects: only a *new* latch resets the Morse queue; the IP is formatted without `String` on the event task; an over-long payload is flagged and answered with HH instead of prefix-matched. Build 1145727 B / 56304 B RAM (`BUZZER_ENABLED=0`: 1145675 B). Verified 2/2 clean cold boots (12.6 s to `publish acknowledged`), `regress.mjs` 6/6, will online → offline at 22.6 s → online, 160-command burst with 168 command lines / 0 malformed / 0 short writes / 0 deferred drops, AP-absent cadence 4 s then 8 s with one orange latch. The 2.4 GHz AP was off during the first half of the round, so the retry path was verified on the real absent AP rather than a forged SSID.
- Boot self-test off the critical path (`AGENTS.md` journey 20). `StatusLed::begin()` no longer blinks with `delay()`; the self-test is a queued `. . .` pattern and a new `settleBeforeRadio()` pumps `flush()` + `update()` through the 5 s window. Reset-edge capture: `self-test queued`/`settling` at +1.7 s (was +3.3 s), `publish acknowledged` at 10.7-11.4 s (was 12.7 s). 3/4 cold boots clean; the fourth hit the first-association stall below and recovered on attempt 1 (ack at 17.5 s). `regress.mjs` 6/6, 5 command replies, 0 queue-full, 0 fault lines. Build 1145811 B / 56304 B RAM. `%TEMP%/mqtt-test/cold-reset.mjs` (Node pulses RTS, timestamps from the EN release) produced no output on this USB-JTAG bridge, so the capture still comes from `boot-timeline.mjs`: esptool `run` then open the port, which catches the boot lines most of the time and drops them when it loses the race.

### 2026-12-04

- Priority-ordered Wi-Fi candidates (`AGENTS.md` journey 21). The ESP32 STA stores one credential at a time and Arduino `WiFiMulti` has no numeric priority, so `secrets.h` now defines `WIFI_APS_INIT` and `wifi_credentials.cpp` owns the single array definition. `wifi_link` walks candidates by descending priority with an 8-bit tried mask; a terminal candidate failure starts the next one immediately, and the backoff is charged only after the whole round fails (8 s if all were absent, 60 s if any was present but rejected). Target `TP-LINK_8065` was written at priority 100, with the previous hotspot retained at priority 50 as a fallback. Both APs were absent during verification: boot tried 100 → 50, exhausted the round at +14.63 s with a 4 s wait, then settled at the 8 s ceiling. Build 1146195 B / 56320 B RAM. A successful association to the target remains unverified until its 2.4 GHz SSID is broadcasting.

### 2026-12-11

- Code review of all ~2k lines found one P0 defect in the Morse playback wake-up: a second job enqueued while a pattern is playing was never dequeued, so a command's reply was stranded behind the blue-R acknowledgement. Reproduced by a faithful Node port of `update()`; `regress.mjs` passed 6/6 only because it asserted the enqueue log, not playback. The same review flagged two hardening items (all-space Morse code, unvalidated `strtoul` filename parsing); the five existing backlog rows were rechecked and left unchanged.
- Fixed both stages in one pass (`AGENTS.md` journey 22). The planned one-line guard (`if (phase == Idle && !dirty.exchange(false)) return;`) was rejected after tracing the real path: both jobs are enqueued back-to-back before the first tick, so the first dequeue still clears the flag with the reply in the queue. `update()` now clears `dirty` only while holding `stateMutex` and only when `queueHead == queueTail`; the fast path is an atomic load. Clearing inside the mutex also closes the dual-core window where a producer could add a job between the queue check and the clear. A playback-stage `[led] play <code>` line was added at dequeue. Hardening: `startNextElement()` reports an element-less pattern instead of silently dropping it, and `listFiles()` requires a leading digit, consumes at least one character and at most six before `.txt`.
- Harness upgraded: `regress.mjs` opens COM3 and asserts the 12 `[led] play` lines in command order (dropping the boot self-test), plus queue-full and fault-line counts. The `%TEMP%/mqtt-test` tree had been pruned to `node_modules` only; scripts were recovered from the session transcript, `package.json` recreated, and `ca.pem` regenerated from `ca_cert.h` (22 lines, DigiCert Global Root G2, exp 2038). `pnpm install --force --config.strict-dep-builds=false` restored the links.
- Verified: build 1146307 B / 56320 B RAM, project sources warning-free, flashed to COM3 with hash verified. Boot 26.9 s to MQTT connect on this run because the priority-100 AP was absent and the priority-50 candidate needed a retry — the unchanged first-association stall. `regress.mjs`: retained online, 6/6 published, 12/12 patterns played in order, 0 queue-full, 0 fault lines. Equivalent state-machine simulation confirms both back-to-back and mid-playback enqueue cases. Build is committed locally but not pushed.
