#pragma once

#include <Arduino.h>
#include <espMqttClient.h>

// MQTT session ownership: TLS setup, the retained last will, the subscribe and
// `online` announce, command parsing and the reconnect schedule.
//
// The library runs its network loop in its own task (priority 1, core 0), so
// there is no hand-rolled pump here and connect() is the only call made from
// the loop task. Callbacks arrive on the MQTT task and only report through the
// hooks below; nothing in this module touches LittleFS.
namespace MqttLink
{
  struct Hooks
  {
    // Session is up and both announce steps were accepted by the outbox:
    // the command subscription and the retained `online` publish. `announced`
    // is false when either returned packet id 0, which means the session is
    // connected but not usable yet.
    void (*onUp)(bool announced);

    // Session is not usable: a connect attempt failed, or an established
    // session dropped. The module has already scheduled the retry.
    void (*onDown)();

    // A message arrived on the command topic, already trimmed of surrounding
    // whitespace. `truncated` marks a payload longer than the internal buffer:
    // its prefix must not be matched as a command.
    void (*onCommand)(const char *payload, bool truncated);
  };

  // Configure credentials, CA, client id, will and callbacks. `clientId` must
  // outlive the session: the library stores the pointer, not a copy.
  void begin(const char *clientId, const Hooks &hooks);

  // Drive the reconnect schedule. `wifiUp` comes from the link layer; a fresh
  // link retries at once and restarts the schedule at the base delay.
  void update(uint32_t now, bool wifiUp);
}
