#pragma once

#include <stdint.h>

// Doubling retry schedule shared by the Wi-Fi link and the MQTT session.
//
// `delay` is the wait that will be used before the next attempt. A fresh
// schedule starts at `base`; every advance doubles it and clamps at the
// ceiling the caller supplies, because the ceiling is not always the same. An
// absent access point is worth re-checking every few seconds — one attempt
// costs a single scan — while a counterpart that keeps refusing the handshake
// is worth backing away from for a minute.
//
// The advance is deliberately part of the same call that returns the wait, so
// there is one owner for the arithmetic and a caller cannot forget to move the
// schedule forward.
struct Backoff
{
  uint32_t base = 0;
  uint32_t delay = 0;

  void begin(uint32_t baseMs)
  {
    base = baseMs;
    delay = baseMs;
  }

  // Back to the first step. Called when the link or the session is restored, so
  // the next outage starts short instead of inheriting a long wait.
  void reset()
  {
    delay = base;
  }

  uint32_t current() const
  {
    return delay;
  }

  // Double for the next wait, clamp at `ceiling`, and return that wait.
  uint32_t advance(uint32_t ceiling)
  {
    delay = delay > ceiling / 2 ? ceiling : delay * 2;
    return delay;
  }
};
