#pragma once

// Credentials are gitignored so a working set never ships in the repository.
// __has_include gives a useful error instead of a missing-file error.
#if !__has_include("secrets.h")
#error "copy secrets.example.h to secrets.h and fill in the credentials"
#else
#include "secrets.h"

#if !defined(WIFI_SSID) || !defined(WIFI_PASSWORD) || \
    !defined(MQTT_HOST) || !defined(MQTT_PORT) || \
    !defined(MQTT_USER) || !defined(MQTT_PASS)
#error "copy secrets.example.h to secrets.h and fill in the credentials"
#endif

#endif

// Wi-Fi must be WPA3-Personal on the 2.4 GHz band.
// MQTT is plain MQTT over TLS (port 8883), not WebSocket (8084).

// Wi-Fi reconnect backoff. The retry loop waits WIFI_RETRY_BASE_MS before
// its first attempt, then doubles the wait after each failed attempt up to
// WIFI_RETRY_MAX_MS. The delay is reset when the link comes back.
#define WIFI_RETRY_BASE_MS 2000
#define WIFI_RETRY_MAX_MS 60000

// Minimum interval between MQTT connection attempts while Wi-Fi is up.
#define MQTT_RECONNECT_DELAY_MS 5000

// Topics
#define TOPIC_STATE "device/state"
#define TOPIC_COMMAND "system/command"

// Onboard RGB LED: WS2812 on GPIO48, driven through RMT.
#define LED_PIN 48
#define LED_COUNT 1
// Brightness (0-255) of all LED signalling.
#define LED_BRIGHTNESS 160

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

// MQTT client id is derived from the MAC address at runtime.
