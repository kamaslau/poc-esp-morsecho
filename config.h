#pragma once

#include <cstddef>
#include <cstdint>

// One station credential. The ESP32 station interface holds a single
// ssid/password pair at a time — the driver cannot remember several networks —
// so a multi-network setup is application-level: WifiLink keeps this list and
// walks it by priority. The number wins, not the position in secrets.h.
struct WifiCredential
{
  const char *ssid;
  const char *password;
  uint16_t priority;
};

// Defined exactly once in wifi_credentials.cpp, from WIFI_APS_INIT in
// secrets.h; a definition in this header would be copied per translation unit.
extern const WifiCredential WIFI_APS[];
extern const size_t WIFI_AP_COUNT;

// Credentials are gitignored so a working set never ships in the repository.
// __has_include gives a useful error instead of a missing-file error.
#if !__has_include("secrets.h")
#error "copy secrets.example.h to secrets.h and fill in the credentials"
#else
#include "secrets.h"

#if !defined(WIFI_APS_INIT) || !defined(MQTT_HOST) || !defined(MQTT_PORT) || \
    !defined(MQTT_USER) || !defined(MQTT_PASS)
#error "copy secrets.example.h to secrets.h and fill in the credentials"
#endif

#endif

// Wi-Fi must be WPA3-Personal on the 2.4 GHz band.
// MQTT is plain MQTT over TLS (port 8883), not WebSocket (8084).

// Wi-Fi reconnect backoff. The retry loop waits WIFI_RETRY_BASE_MS before its
// first attempt, then doubles the wait after each failed attempt. The delay is
// reset when the link comes back.
//
// The ceiling depends on why the attempt failed. A present AP that rejects the
// association is a counterpart worth backing off from, so the wait climbs to
// WIFI_RETRY_MAX_MS. An absent AP is not a counterpart at all: an attempt costs
// one scan and returns "no ssid", so the wait stops at WIFI_NO_AP_RETRY_MAX_MS.
// Without the shorter ceiling the device sits idle for a minute after the AP
// returns, which on a desk POC is the difference between "it reconnected" and
// "it is dead".
#define WIFI_RETRY_BASE_MS 2000
#define WIFI_RETRY_MAX_MS 60000
#define WIFI_NO_AP_RETRY_MAX_MS 8000

// Minimum time an attempt stays open before a terminal status is believed. The
// driver keeps the last status until it produces a new one, so a status read
// immediately after begin() still shows the previous attempt's "no ssid"; read
// too early, every retry would be closed in the same tick it was issued and the
// log could never say what actually happened. Three seconds is about one scan.
#define WIFI_SCAN_GRACE_MS 3000

// Boot settle window. setup() finishes the on-device bring-up first (LittleFS
// mount, PSRAM check, LED driver, the SDK's own tasks) and only then waits this
// long before starting the radio. Starting it earlier races those tasks: the
// first association gets aborted or delayed, and the log reads like a network
// failure that never happened.
#define BOOT_SETTLE_MS 5000

// How long one association attempt may stay open before the next begin() is
// allowed. An attempt closes early when the driver reports a terminal status
// (no SSID, connect failed, connection lost) or a link; otherwise it is closed
// when this window expires, because the station occasionally accepts connect()
// and then never associates — the pre-5 s code hid that behind a blind retry
// every 2 s. Six seconds is roughly twice the slowest healthy association seen
// on this board. While an attempt is open no second begin() is issued: the
// driver rejects it ("sta is connecting, cannot set config") and the first
// attempt dies with it.
#define WIFI_ATTEMPT_TIMEOUT_MS 6000

// MQTT reconnect backoff. Mirrors the Wi-Fi policy: the first retry waits
// MQTT_RETRY_BASE_MS and the wait doubles after every attempt, capped at
// MQTT_RETRY_MAX_MS. A flat interval hammers a broker that is throttling the
// client id and keeps the penalty alive.
#define MQTT_RETRY_BASE_MS 2000
#define MQTT_RETRY_MAX_MS 60000

// Wi-Fi modem sleep. Disabled by default because it adds up to ~300 ms of
// latency to inbound packets, which is visible on a command round trip. Set to
// 1 on a battery-powered build to trade responsiveness for about 20-30 mA.
#define WIFI_POWER_SAVE 0

// Topics
#define TOPIC_STATE "device/state"
#define TOPIC_COMMAND "system/command"

// Values carried on TOPIC_STATE. Both are published retained at QoS 1:
// `online` by the device on every successful connect, `offline` by the broker
// as the last will when the client drops without sending DISCONNECT (power
// cut, watchdog reset, radio loss). Because the will is retained it overwrites
// the stale `online` instead of leaving it behind for the next reader.
#define STATE_ONLINE "online"
#define STATE_OFFLINE "offline"

// Onboard RGB LED: WS2812 on GPIO48, driven through RMT.
#define LED_PIN 48
#define LED_COUNT 1
// Brightness (0-255) of all LED signalling.
#define LED_BRIGHTNESS 160

// Active buzzer: '+' to 3V3, '-' to GPIO4. The GPIO completes the circuit
// by sinking, so LOW sounds and HIGH is silent. Verified on hardware: 3V3/GND
// produced a continuous tone. It follows the LED's on/off edges so the audible
// rhythm matches the visual one. A piezo active buzzer draws roughly 6-25 mA,
// within the GPIO's sink capability. Set BUZZER_ACTIVE_HIGH to 1 if the module
// is wired the other way round ('+' to GPIO, '-' to GND).
#define BUZZER_PIN 4
#define BUZZER_ACTIVE_HIGH 0

// Set to 0 when the board has no buzzer fitted. A one-wire active buzzer has
// no feedback path, so availability is declared here rather than probed at
// runtime. When disabled the sketch reports the absence once at boot, skips
// every buzzer write and keeps signalling with the LED alone. This is a
// supported configuration: it never latches a hardware fault and never stops
// the device.
#ifndef BUZZER_ENABLED
#define BUZZER_ENABLED 1
#endif

// Morse timing: dot = 1 unit, dash = 3 units, element gap = 1 unit,
// letter gap = 3 units. Every queued pattern ends with a dark gap so two
// groups (e.g. blue R and the command reply) are easy to tell apart.
#define MORSE_UNIT_MS 200
#define MORSE_GROUP_GAP_MS 1000

// On-device log rotation. Files are capped at LOG_FILE_MAX_BYTES; when the
// number of files exceeds LOG_MAX_FILES the oldest is deleted (FIFO).
// Hard cap = 8192 * 8 = 65536 bytes (64 KB).
#define LOG_FILE_MAX_BYTES 8192
#define LOG_MAX_FILES 8

// The current log file stays open between lines. LittleFS keeps writes in a
// cache page until the file is synced, so the handle is flushed at most once
// per interval: a crash then loses at most this much of the newest log, while
// a sync per line would commit a flash page for every line written.
#define LOG_SYNC_INTERVAL_MS 1000

// MQTT client id is derived from the MAC address at runtime.
