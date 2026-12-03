#pragma once

#include <Arduino.h>
#include <WiFi.h>

// Wi-Fi ownership: one association attempt at a time, a priority-ordered
// candidate list, a doubling retry schedule, and status transitions written to
// the log. A candidate that is absent falls through to the next one in the same
// round; the backoff starts only after every candidate has failed.
//
// The SDK auto-reconnect is deliberately off. It retries on its own schedule,
// bypassing the backoff, and its attempts are invisible to the log — which is
// how a healthy boot once read as a network failure.
//
// Call order: begin() from setup(), after the caller's own settle window, then
// update() on every loop iteration. Both must run on the loop task; the event
// callback runs on the esp_event task and only reports.
namespace WifiLink
{
  // Configure the radio and issue the first association. Returns immediately:
  // the caller decides when the radio may start.
  void begin();

  // Register the "link is unusable" callback. It fires when an attempt ends in
  // a terminal driver status, and when a link that existed drops. The
  // disconnection the driver emits before the first association is filtered
  // out, because it is not a failure and must not paint a fault colour.
  // Runs on the esp_event task; keep it short and do not block.
  void setUnavailableHandler(void (*handler)());

  // Sample the driver, log status transitions and drive the retry schedule.
  // Call once per loop iteration, before anything that asks connected().
  void update();

  // Last sampled state, so the rest of the loop does not need another driver
  // call per tick.
  bool connected();
}
