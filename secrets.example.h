#pragma once

// Copy this file to secrets.h and fill in the values below.
// secrets.h is gitignored: a credential that works must not live in a
// public repository.

// Wi-Fi candidates, highest priority first in practice (the firmware sorts by
// the numeric priority). An absent candidate falls through to the next one
// without waiting for the reconnect backoff. At least one entry is required.
#define WIFI_APS_INIT                                      \
  {"YOUR_WIFI_SSID", "YOUR_WIFI_PASSWORD", 100},           \
  {"FALLBACK_WIFI_SSID", "FALLBACK_WIFI_PASSWORD", 50}

#define MQTT_HOST "your-broker.example.com"
#define MQTT_PORT 8883
#define MQTT_USER "YOUR_MQTT_USER"
#define MQTT_PASS "YOUR_MQTT_PASSWORD"
