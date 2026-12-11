#include "status_led.h"

#include <FastLED.h>

#include <atomic>

#include "config.h"
#include "log.h"

namespace StatusLed
{
  // Single definitions for the constants declared in status_led.h.
  const char MORSE_AR[]  = ".-.-.";
  const char MORSE_R[]   = ".-.";
  const char MORSE_SOS[] = "...  ---  ...";
  const char MORSE_HH[]  = "....  ....";

  const CRGB COLOUR_SOS     = CRGB(255, 0, 0);   // red, blinking reply
  const CRGB COLOUR_LIVEZ   = CRGB(0, 255, 0);   // green, blinking reply
  const CRGB COLOUR_UNKNOWN = CRGB::White;       // white, blinking reply

  static const CRGB COLOUR_TRAFFIC = CRGB(0, 0, 255);     // blue, sent/received
  static const CRGB COLOUR_NETWORK  = CRGB(255, 165, 0);   // orange, solid
  static const CRGB COLOUR_BUSINESS = CRGB(255, 255, 0);   // yellow, solid
  static const CRGB COLOUR_HARDWARE = CRGB(255, 0, 0);     // red, solid

#if BUZZER_ENABLED
#if BUZZER_ACTIVE_HIGH
  static const int BUZZER_ON_LEVEL = HIGH;
  static const int BUZZER_OFF_LEVEL = LOW;
#else
  static const int BUZZER_ON_LEVEL = LOW;
  static const int BUZZER_OFF_LEVEL = HIGH;
#endif
#endif

  static CRGB leds[LED_COUNT];
  static CRGB lastColour = CRGB::Black;
  static SemaphoreHandle_t stateMutex = nullptr;

  // Both are touched only by the main loop: update() sets the mute flag from
  // the fault state, show() derives the buzzer level from the LED colour.
  static bool buzzerMuted = false;
#if BUZZER_ENABLED
  static bool lastBuzzerOn = false;
#endif

  // Bounded queue shared with the MQTT task. Codes must have static lifetime.
  static const size_t QUEUE_SIZE = 8;
  struct FlashJob
  {
    CRGB colour;
    const char *code;
  };
  static FlashJob queue[QUEUE_SIZE];
  static size_t queueHead = 0;
  static size_t queueTail = 0;
  // Written by MQTT callbacks under stateMutex, returned without the lock by
  // takeDroppedJobs(): the consumer swaps the counter to zero, so it never
  // needs to read a value that is being incremented.
  static std::atomic<uint32_t> droppedJobs{0};

  // Set by every producer (enqueue, setFault) and cleared by update() only
  // when the queue has been drained. When it is clear and nothing is playing,
  // update() has no work and skips the lock; it runs 100 times a second,
  // almost always idle.
  static std::atomic<bool> dirty{true};

  static uint8_t activeFaults = FAULT_NONE;
  // A latch asks for a queue reset instead of performing one: `phase`, `cursor`
  // and `phaseStart` belong to the loop task, and writing them from an MQTT
  // callback would be a data race with update().
  static bool queueResetPending = false;

  // Playback cursor is touched only by update() running on the main loop.
  static const char *cursor = nullptr;
  static CRGB jobColour = CRGB::Black;
  static uint16_t onMs = 0;
  static uint16_t offMs = 0;
  static uint32_t phaseStart = 0;
  // Set when the current element is the last of its group: the following off
  // period is the group gap, after which playback returns to Idle.
  static bool finalElement = false;
  static enum class Phase : uint8_t { Idle, On, Off } phase = Phase::Idle;

  // Sound follows the LED edges on the same call, so the buzzer and the
  // WS2812 switch within microseconds of each other. Latched faults are
  // solid colours and must stay silent, hence buzzerMuted.
  static void setBuzzer(bool on)
  {
#if BUZZER_ENABLED
    if (on == lastBuzzerOn)
    {
      return;
    }
    lastBuzzerOn = on;
    digitalWrite(BUZZER_PIN, on ? BUZZER_ON_LEVEL : BUZZER_OFF_LEVEL);
#else
    // No buzzer fitted: LED-only operation. Keep the signature so show()
    // needs no conditional and the audio path can be compiled out entirely.
    (void)on;
#endif
  }

  static void show(CRGB colour)
  {
    // Update the buzzer before the early return: a fault can be cleared while
    // the LED colour is unchanged, and the sound state still needs to follow.
    setBuzzer(!buzzerMuted && colour != CRGB::Black);
    if (colour == lastColour)
    {
      return;
    }
    lastColour = colour;
    leds[0] = colour;
    FastLED.show();
  }

  // Advance the cursor to the next element and switch the LED on. A space in
  // the code extends the preceding element gap to three units (letter gap).
  // startAt carries the schedule forward: using millis() here would add one
  // loop tick of drift to every element, which is audible on a long pattern.
  static void startNextElement(uint32_t startAt)
  {
    while (*cursor == ' ')
    {
      ++cursor;
    }
    if (*cursor == '\0')
    {
      // Defensive: a code with no dot or dash has no frame to show. The five
      // built-in constants always contain elements, but a future caller could
      // pass an all-space string; report the skip instead of silently letting
      // the job vanish as an invisible frame.
      DeviceLog::write("[led] Morse pattern has no elements; skipped\n");
      phase = Phase::Idle;
      return;
    }

    onMs = (*cursor == '-') ? 3 * MORSE_UNIT_MS : MORSE_UNIT_MS;
    ++cursor;
    offMs = MORSE_UNIT_MS;
    if (*cursor == ' ')
    {
      // One space = element gap (1 unit); two spaces = letter gap (3 units).
      size_t spaces = 0;
      while (*cursor == ' ')
      {
        ++cursor;
        ++spaces;
      }
      if (spaces >= 2)
      {
        offMs = 3 * MORSE_UNIT_MS;
      }
    }

    // The dark time after the final element is the inter-group gap, not the
    // usual 1-unit element gap. This keeps blue R -> command reply at 1 s.
    finalElement = (*cursor == '\0');
    if (finalElement)
    {
      offMs = MORSE_GROUP_GAP_MS;
    }

    phase = Phase::On;
    phaseStart = startAt;
    show(jobColour);
  }

  bool buzzerAvailable()
  {
    return BUZZER_ENABLED != 0;
  }

  bool begin()
  {
#if BUZZER_ENABLED
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, BUZZER_OFF_LEVEL);
    lastBuzzerOn = false;
#else
    // Report once and carry on: LED-only signalling is a supported mode, not
    // a hardware fault, so setup() never latches FAULT_HARDWARE or stops.
    DeviceLog::write("[buzzer] unavailable (BUZZER_ENABLED=0); LED-only, continuing\n");
#endif

    FastLED.addLeds<WS2812, LED_PIN, GRB>(leds, LED_COUNT);
    FastLED.setBrightness(LED_BRIGHTNESS);
    stateMutex = xSemaphoreCreateMutex();
    const bool ok = stateMutex != nullptr;

    // Latch a known-off frame. The strip keeps whatever it held at power-on and
    // show() would skip black because lastColour already starts black.
    FastLED.clear(true);
    lastColour = CRGB::Black;
    return ok;
  }

  static void enqueue(CRGB colour, const char *code)
  {
    if (stateMutex == nullptr || code == nullptr)
    {
      return;
    }
    xSemaphoreTake(stateMutex, portMAX_DELAY);
    const size_t next = (queueTail + 1) % QUEUE_SIZE;
    const bool queued = next != queueHead;
    if (queued)
    {
      queue[queueTail] = FlashJob{colour, code};
      queueTail = next;
    }
    else
    {
      // Counter only: takeDroppedJobs() reports it from the loop task.
      droppedJobs.fetch_add(1, std::memory_order_relaxed);
    }
    xSemaphoreGive(stateMutex);
    if (queued)
    {
      dirty.store(true);
    }
  }

  static const char *faultName(uint8_t fault)
  {
    if (fault & FAULT_HARDWARE) return "hardware";
    if (fault & FAULT_BUSINESS) return "business";
    if (fault & FAULT_NETWORK) return "network";
    return "none";
  }

  void signalSent()
  {
    DeviceLog::defer("[led] queued blue AR (sent)\n");
    enqueue(COLOUR_TRAFFIC, MORSE_AR);
  }

  void signalReceived()
  {
    DeviceLog::defer("[led] queued blue R (received)\n");
    enqueue(COLOUR_TRAFFIC, MORSE_R);
  }

  void playMorse(CRGB colour, const char *code)
  {
    DeviceLog::defer("[led] queued command Morse: %s\n", code);
    enqueue(colour, code);
  }

  // Self-test pattern: three white blinks, one unit lit and one unit dark each.
  // Queued like a command reply, so the check covers the mutex, the queue and
  // the playback engine instead of only the RMT output.
  static const char MORSE_SELFTEST[] = ". . .";

  void selfTest()
  {
    DeviceLog::write("[led] self-test queued: three white blinks\n");
    enqueue(CRGB::White, MORSE_SELFTEST);
  }

  void setFault(Fault fault, bool active)
  {
    if (stateMutex == nullptr)
    {
      return;
    }
    xSemaphoreTake(stateMutex, portMAX_DELAY);
    const bool wasActive = (activeFaults & fault) != 0;
    if (active)
    {
      activeFaults |= fault;
    }
    else
    {
      activeFaults &= ~fault;
    }
    const bool changed = active != wasActive;
    // Only a *new* latch clears pending patterns, and clearing a fault never
    // does: the recovery path queues traffic (the `online` publish) that must
    // stay visible. A repeated notification for a fault that is already
    // latched — every failed connect attempt sends one — must not keep
    // discarding what was queued since the first one.
    if (active && changed)
    {
      queueResetPending = true;
    }
    xSemaphoreGive(stateMutex);

    if (changed)
    {
      dirty.store(true);
      DeviceLog::defer("[led] fault %s %s\n", faultName(fault),
                       active ? "latched" : "cleared");
    }
  }

  void update()
  {
    // Nothing was queued or latched since the last tick, and nothing is
    // playing: the LED and the buzzer already show the right state, so the
    // mutex round trip would buy nothing. The flag is cleared only after the
    // queue is drained (below), never here: clearing it on every tick lost
    // the wakeup for patterns enqueued while another pattern was playing.
    if (!dirty.load(std::memory_order_relaxed) && phase == Phase::Idle)
    {
      return;
    }

    uint8_t fault = FAULT_NONE;
    bool resetPending = false;
    FlashJob job{CRGB::Black, nullptr};

    if (stateMutex != nullptr)
    {
      // Blocking take. Callbacks hold this mutex for a few instructions, and a
      // timed take could fail and let a traffic colour render over a fault.
      xSemaphoreTake(stateMutex, portMAX_DELAY);
      fault = activeFaults;
      resetPending = queueResetPending;
      queueResetPending = false;
      if (resetPending)
      {
        queueHead = queueTail = 0;
      }
      if (fault == FAULT_NONE && phase == Phase::Idle && queueHead != queueTail)
      {
        job = queue[queueHead];
        queueHead = (queueHead + 1) % QUEUE_SIZE;
      }
      // Clear the wake flag only when no job is left. Producers add entries
      // under this same mutex and set dirty after releasing it, so an entry
      // added after our take() re-arms the flag; a pattern enqueued during
      // playback therefore survives to the Idle tick that follows it.
      if (queueHead == queueTail)
      {
        dirty.store(false, std::memory_order_relaxed);
      }
      xSemaphoreGive(stateMutex);
    }

    // Applying the reset here, on the task that owns the cursor, keeps the
    // playback state single-threaded.
    if (resetPending)
    {
      phase = Phase::Idle;
      cursor = nullptr;
    }

    // Solid fault colours are silent. Set this before any show() call so the
    // latch silences the buzzer on the very next loop tick (<= 10 ms).
    buzzerMuted = fault != FAULT_NONE;

    if (fault != FAULT_NONE)
    {
      if (fault & FAULT_HARDWARE)
      {
        show(COLOUR_HARDWARE);
      }
      else if (fault & FAULT_BUSINESS)
      {
        show(COLOUR_BUSINESS);
      }
      else
      {
        show(COLOUR_NETWORK);
      }
      return;
    }

    if (phase == Phase::Idle)
    {
      if (job.code == nullptr)
      {
        show(CRGB::Black);
        return;
      }
      // Emit at the playback stage, not at enqueue time: a "queued" line says
      // nothing about whether the pattern ever reached the output engine.
      // This is the line a host test asserts on.
      DeviceLog::write("[led] play %s\n", job.code);
      jobColour = job.colour;
      cursor = job.code;
      startNextElement(millis());
      return;
    }

    const uint32_t now = millis();
    if (phase == Phase::On && now - phaseStart >= onMs)
    {
      show(CRGB::Black);
      phase = Phase::Off;
      phaseStart += onMs;
    }
    else if (phase == Phase::Off && now - phaseStart >= offMs)
    {
      if (finalElement)
      {
        phase = Phase::Idle;
      }
      else
      {
        startNextElement(phaseStart + offMs);
      }
    }
  }

  uint32_t takeDroppedJobs()
  {
    // Lock-free: the counter is only ever incremented by producers, and the
    // consumer swaps it to zero, so no value is read mid-update.
    return droppedJobs.exchange(0, std::memory_order_relaxed);
  }
}
