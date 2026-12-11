# Memory — poc-esp-morsecho

This is the repository's single in-tree memory file. Everything needed to understand and operate the project is in this repository: `README.md` for behaviour and usage, `AGENTS.md` for design history, constraints and the optimisation backlog, this file for environment-specific operation, open work and pitfalls. A clone therefore carries the full knowledge base; nothing lives only in a tool's private memory. Stable design decisions go to `AGENTS.md`, user-facing behaviour to `README.md`, and only machine-local facts or unfinished work here.

## Repository

- Code: this repository on branch `main`; remote `git@github.com:kamaslau/poc-esp-morsecho.git` (public). Use `git log -1` for the current HEAD — never record a hash here, it goes stale immediately.
- Commits stay local unless the user asks to push; `origin/main` deliberately lags behind.
- `secrets.h` is gitignored. A fresh clone has no credentials: copy `secrets.example.h`, then fill in `WIFI_APS_INIT` and the MQTT settings.

## Build and flash

- CLI: `C:/Users/kamas/AppData/Local/arduino-cli/arduino-cli.exe`; FQBN `esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi`.
- Compile with `--build-path C:/Users/kamas/AppData/Local/Temp/esp-build-wifi .`, then upload with `-p COM3` **using the same build path**; a fresh path costs 10+ minutes on this machine.
- Buzzerless build: add `--build-property "compiler.cpp.extra_flags=-DBUZZER_ENABLED=0"` and a second build path (`esp-build-wifi-nobuz`).
- `monitor` takes the baud rate as `-c 115200` (`-b` means FQBN), but it exits when stdout is not a TTY.
- esptool: `C:/Users/kamas/AppData/Local/Arduino15/packages/esp32/tools/esptool_py/5.3.1/esptool.exe`.

## Toolchain and device

Version table, install commands and the hardware table are authoritative in `README.md` under *Toolchain* and *Hardware* — not duplicated here. Machine-local paths and the FQBN are under *Build and flash* above. Two facts worth keeping next to the commands: there is no `sketch.yaml` (profile mode cannot resolve espMqttClient), and the board is a 2.4 GHz-only ESP32-S3 on COM3.

## Invariants

The invariants are the stable rules a contributor must not break; `AGENTS.md` under *Constraints to read before changing code* is the authoritative list with the reason for each. The load-bearing ones in one line each:

- `device/state` retained QoS 1 `online` / broker will `offline`; `system/command` not retained; unknown payload answers HH.
- Fault priority hardware > business > network; latched faults are solid and silent; latching drops the Morse queue, clearing keeps recovery traffic.
- Playback state is touched only by `update()`; callbacks enqueue or set `queueResetPending`; `dirty` is cleared under `stateMutex` only when the queue is drained.
- No callback allocates or touches LittleFS; command payloads live in a fixed buffer; the IP is formatted into a stack buffer.
- One owner per retry schedule (`backoff.h`) and per flash commit (`syncIfDue()` from `flush()`); idle ticks take no lock.
- Serial is best-effort (`Serial.setTxTimeoutMs(0)`), the LittleFS copy is authoritative.
- Wi-Fi: 5 s settle, NVS credentials erased before the first `begin()`, SDK auto-reconnect off, candidates tried by priority, backoff starts only after a whole round fails (8 s all-absent, 60 s rejected).
- MQTT: 2 s → 60 s backoff, reset on connection or fresh link; the will payload must outlive the connection.

## Open work

- **Intermittent first-association stall.** Roughly one cold boot in eight shows `status=6 (disconnected)` right after the settle window, no `associated` for the full 6 s window, then `attempt failed: no link within the window, next in 4000 ms`; the next attempt connects normally (ack at ~17.5 s instead of ~11 s). Erasing NVS credentials made it rarer, not impossible. The retry makes it harmless apart from ~8 s extra on that boot. Next step: log `WiFi.disconnectReason()` per attempt; if the driver reports nothing, try an explicit `WiFi.scanNetworks()` before `begin()`.
- **Optimisation candidates** are ranked in `AGENTS.md` under *Optimisation backlog*. Read that table before proposing performance work; each row records why it was deliberately left undone.

## Pitfalls

- A Node probe whose `setTimeout` is never cleared prints a stale "none" line later and reads like a wrong result; `lwt3.mjs` clears its timer.
- A raw LittleFS dump contains every historical block (copy-on-write), so repeated boot strings are snapshots, not reboots.
- USB-JTAG bridge: DTR drives GPIO0 (`false` = download mode), RTS drives EN. Driving those lines from `node-serialport` did not reset the board, so use esptool `run` for a reset and accept that the first boot lines can be missed.
- `arduino-cli` writes to `C:\tmp` when a `/tmp` path is passed through the Bash tool; use explicit `C:/Users/kamas/AppData/Local/Temp/...`.
- Python is only available as the `py -3` launcher; a script rewriting a file must write `newline='\n'` with `encoding='utf-8'` or it converts the whole file to CRLF.
- A retained `livez` on `system/command` replays on every reconnect; clear it with an empty retained publish before a clean test run.
- `arduino-cli compile` skips unchanged sources, so `--warnings all` reports nothing for them; `touch *.ino *.cpp *.h` first. `--clean` takes over ten minutes here and gets killed, so never use it to force a warning pass.

## Test harness

The host-side harness is a local convenience, not part of the knowledge base: its full acceptance criteria are in `AGENTS.md` under *End-to-end criteria* and the commands are in `README.md` under *Verify*, so a clone can reproduce every check without those scripts. On this machine they live in `%TEMP%/mqtt-test/` and get pruned by the OS; rebuild there when needed.

- Scripts: `boot-timeline.mjs` (timed serial capture), `regress.mjs` (six commands plus playback assertions), `lwt3.mjs` (will keepalive), `rotation.mjs` (log rotation), `drop-test.mjs` (link drop and recovery), `reset-capture.mjs`.
- `package.json` needs `mqtt` and `serialport`; install with `pnpm install --force --config.strict-dep-builds=false` — without that flag pnpm 12 aborts on `ERR_PNPM_IGNORED_BUILDS` for `@serialport/bindings-cpp`, though the prebuilt binding works.
- `ca.pem` is exported from the repo's `ca_cert.h` with `sed -n 's/^ *"\(.*\)\\n".*$/\1/p' ca_cert.h > ca.pem` (22 lines, DigiCert Global Root G2); `secrets.h` is parsed for credentials but never printed.
- `regress.mjs` asserts the 12 `[led] play <code>` lines in command order — playback, not the enqueue-time `[led] queued ...` line, which passed 6/6 while replies were still stranded.
